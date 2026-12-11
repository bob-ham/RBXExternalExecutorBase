cmake_minimum_required(VERSION 3.20)

project(rexec LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Emit compile_commands.json for clangd (honored by Ninja/Makefile generators).
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---------------------------------------------------------------------------
# Luau source
# ---------------------------------------------------------------------------
include(FetchContent)

set(REXEC_LUAU_REPO "https://github.com/luau-lang/luau.git" CACHE STRING "Luau git repository")
set(REXEC_LUAU_TAG  "0.749"                                  CACHE STRING "Luau git tag or commit")
# Optional: point at an existing full Luau checkout instead of fetching.
set(REXEC_LUAU_SOURCE_DIR "" CACHE PATH "Use a local Luau source tree instead of fetching")

# Keep the dependency lean: we only need the libraries.
set(LUAU_BUILD_CLI   OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_WEB   OFF CACHE BOOL "" FORCE)

if(REXEC_LUAU_SOURCE_DIR)
    add_subdirectory("${REXEC_LUAU_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/luau")
    set(REXEC_LUAU_DIR "${REXEC_LUAU_SOURCE_DIR}")
else()
    FetchContent_Declare(luau
        GIT_REPOSITORY "${REXEC_LUAU_REPO}"
        GIT_TAG        "${REXEC_LUAU_TAG}"
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(luau)
    set(REXEC_LUAU_DIR "${luau_SOURCE_DIR}")
endif()

# ---------------------------------------------------------------------------
# Patch Luau's Compiler.cpp: force the LOP_CAPTURE emit to use capture type 2
# ---------------------------------------------------------------------------
set(REXEC_LUAU_COMPILER_CPP "${REXEC_LUAU_DIR}/Compiler/src/Compiler.cpp")

if(EXISTS "${REXEC_LUAU_COMPILER_CPP}")
    file(READ "${REXEC_LUAU_COMPILER_CPP}" REXEC_COMPILER_SRC)

    string(REGEX REPLACE
        "bytecode\\.emitABC\\(LOP_CAPTURE, uint8_t\\(c\\.type\\), c\\.data, [^;]*\\);"
        "bytecode.emitABC(LOP_CAPTURE, uint8_t(c.type), c.data, 2);"
        REXEC_COMPILER_PATCHED
        "${REXEC_COMPILER_SRC}")

    if(REXEC_COMPILER_PATCHED STREQUAL REXEC_COMPILER_SRC)
        message(STATUS "rexec: LOP_CAPTURE emit already patched or not found in Compiler.cpp")
    else()
        file(WRITE "${REXEC_LUAU_COMPILER_CPP}" "${REXEC_COMPILER_PATCHED}")
        message(STATUS "rexec: patched LOP_CAPTURE emit in ${REXEC_LUAU_COMPILER_CPP}")
    endif()
else()
    message(WARNING "rexec: Compiler.cpp not found at ${REXEC_LUAU_COMPILER_CPP}")
endif()

# ---------------------------------------------------------------------------
# Patch Luau: bytecode instruction encoder (BytecodeBuilder + Luau::compile)
# ---------------------------------------------------------------------------
# Upstream Luau has neither a BytecodeEncoder interface nor an encoder
# parameter on Luau::compile, so this adds the API most Luau forks expose:
#
#     struct BytecodeEncoder
#     {
#         virtual ~BytecodeEncoder() = default;
#         virtual void encode(uint32_t* data, size_t count) = 0;
#     };
#
#     builder.setEncoder(&encoder);                     // optional
#     std::string bc = Luau::compile(src, opts, {}, &encoder);
#
# encode() is called with the raw instruction stream of every proto right
# before it is serialized, so an encoder can rewrite/permute it:
#
#     struct MyEncoder : Luau::BytecodeEncoder
#     {
#         void encode(uint32_t* data, size_t count) override { ... }
#     };
#
#     MyEncoder enc;
#     std::string bc = Luau::compile(source, options, {}, &enc);
#
# BytecodeBuilder::encode also stays virtual, so subclassing the builder and
# overriding it directly keeps working.
#
# Every patch is idempotent and re-applied after a fresh FetchContent checkout.
set(REXEC_LUAU_BB_HEADER    "${REXEC_LUAU_DIR}/Bytecode/include/Luau/BytecodeBuilder.h")
set(REXEC_LUAU_BB_SOURCE    "${REXEC_LUAU_DIR}/Bytecode/src/BytecodeBuilder.cpp")
set(REXEC_LUAU_COMPILER_HDR "${REXEC_LUAU_DIR}/Compiler/include/Luau/Compiler.h")
set(REXEC_LUAU_COMPILER_SRC "${REXEC_LUAU_DIR}/Compiler/src/Compiler.cpp")

if(EXISTS "${REXEC_LUAU_BB_HEADER}" AND EXISTS "${REXEC_LUAU_BB_SOURCE}"
   AND EXISTS "${REXEC_LUAU_COMPILER_HDR}" AND EXISTS "${REXEC_LUAU_COMPILER_SRC}")
    # Match the line endings the checkout uses (git may emit CRLF on Windows).
    file(READ "${REXEC_LUAU_BB_SOURCE}" REXEC_BB_PROBE)
    if(REXEC_BB_PROBE MATCHES "\r\n")
        set(REXEC_NL "\r\n")
    else()
        set(REXEC_NL "\n")
    endif()
    unset(REXEC_BB_PROBE)

    # -----------------------------------------------------------------------
    # BytecodeBuilder.h: BytecodeEncoder interface + setEncoder + virtual hook
    # -----------------------------------------------------------------------
    file(READ "${REXEC_LUAU_BB_HEADER}" REXEC_BB_H)

    string(CONCAT REXEC_ENCODER_CLASS
        "// Optional instruction encoder; matches the API used by Luau forks." "${REXEC_NL}"
        "//   struct MyEncoder : Luau::BytecodeEncoder" "${REXEC_NL}"
        "//   {" "${REXEC_NL}"
        "//       void encode(uint32_t* data, size_t count) override;" "${REXEC_NL}"
        "//   };" "${REXEC_NL}"
        "class BytecodeEncoder" "${REXEC_NL}"
        "{" "${REXEC_NL}"
        "public:" "${REXEC_NL}"
        "    virtual ~BytecodeEncoder() = default;" "${REXEC_NL}"
        "${REXEC_NL}"
        "    // data holds count 32-bit instruction words for one proto, in place;" "${REXEC_NL}"
        "    // the builder writes them straight after this call." "${REXEC_NL}"
        "    virtual void encode(uint32_t* data, size_t count) = 0;" "${REXEC_NL}"
        "};")

    # The first revision of this patch emitted an empty body; upgrade it so the
    # external encoder (if any) is forwarded to.
    set(REXEC_ENCODE_HOOK_OLD "    virtual void encode(uint32_t* data, size_t count) {}")

    # setEncoder() must be public: Luau::compile() calls it on a plain builder.
    string(CONCAT REXEC_ENCODE_HOOK
        "    virtual void encode(uint32_t* data, size_t count)" "${REXEC_NL}"
        "    {" "${REXEC_NL}"
        "        if (encoder)" "${REXEC_NL}"
        "            encoder->encode(data, count);" "${REXEC_NL}"
        "    }" "${REXEC_NL}"
        "${REXEC_NL}"
        "public:" "${REXEC_NL}"
        "    void setEncoder(BytecodeEncoder* enc)" "${REXEC_NL}"
        "    {" "${REXEC_NL}"
        "        encoder = enc;" "${REXEC_NL}"
        "    }" "${REXEC_NL}"
        "${REXEC_NL}"
        "protected:" "${REXEC_NL}"
        "    BytecodeEncoder* encoder = nullptr;" "${REXEC_NL}")

    # Earlier revision of this patch left setEncoder() in the protected section.
    string(CONCAT REXEC_ENCODE_HOOK_V1
        "    virtual void encode(uint32_t* data, size_t count)" "${REXEC_NL}"
        "    {" "${REXEC_NL}"
        "        if (encoder)" "${REXEC_NL}"
        "            encoder->encode(data, count);" "${REXEC_NL}"
        "    }" "${REXEC_NL}"
        "${REXEC_NL}"
        "    void setEncoder(BytecodeEncoder* enc)" "${REXEC_NL}"
        "    {" "${REXEC_NL}"
        "        encoder = enc;" "${REXEC_NL}"
        "    }" "${REXEC_NL}"
        "${REXEC_NL}"
        "    BytecodeEncoder* encoder = nullptr;" "${REXEC_NL}")

    if(REXEC_BB_H MATCHES "class BytecodeEncoder")
        message(STATUS "rexec: Luau::BytecodeEncoder already declared")
    else()
        string(REPLACE
            "class BytecodeBuilder"
            "${REXEC_ENCODER_CLASS}${REXEC_NL}${REXEC_NL}class BytecodeBuilder"
            REXEC_BB_H_PATCHED
            "${REXEC_BB_H}")

        if(REXEC_BB_H_PATCHED STREQUAL REXEC_BB_H)
            message(WARNING "rexec: could not locate 'class BytecodeBuilder' in ${REXEC_LUAU_BB_HEADER}")
        else()
            set(REXEC_BB_H "${REXEC_BB_H_PATCHED}")
            file(WRITE "${REXEC_LUAU_BB_HEADER}" "${REXEC_BB_H}")
            message(STATUS "rexec: added Luau::BytecodeEncoder to ${REXEC_LUAU_BB_HEADER}")
        endif()
    endif()

    string(FIND "${REXEC_BB_H}" "${REXEC_ENCODE_HOOK_OLD}" REXEC_OLD_HOOK_POS)
    string(FIND "${REXEC_BB_H}" "${REXEC_ENCODE_HOOK_V1}" REXEC_V1_HOOK_POS)
    string(FIND "${REXEC_BB_H}" "${REXEC_ENCODE_HOOK}" REXEC_CURRENT_HOOK_POS)

    if(NOT REXEC_CURRENT_HOOK_POS EQUAL -1)
        message(STATUS "rexec: BytecodeBuilder::encode hook already present")
    elseif(NOT REXEC_V1_HOOK_POS EQUAL -1)
        # Upgrade the revision that left setEncoder() protected.
        string(REPLACE "${REXEC_ENCODE_HOOK_V1}" "${REXEC_ENCODE_HOOK}" REXEC_BB_H_PATCHED "${REXEC_BB_H}")
        set(REXEC_BB_H "${REXEC_BB_H_PATCHED}")
        file(WRITE "${REXEC_LUAU_BB_HEADER}" "${REXEC_BB_H}")
        message(STATUS "rexec: made BytecodeBuilder::setEncoder() public")
    elseif(NOT REXEC_OLD_HOOK_POS EQUAL -1)
        # Upgrade the empty-body revision.
        string(REPLACE "${REXEC_ENCODE_HOOK_OLD}" "${REXEC_ENCODE_HOOK}" REXEC_BB_H_PATCHED "${REXEC_BB_H}")
        set(REXEC_BB_H "${REXEC_BB_H_PATCHED}")
        file(WRITE "${REXEC_LUAU_BB_HEADER}" "${REXEC_BB_H}")
        message(STATUS "rexec: upgraded BytecodeBuilder::encode hook to forward to setEncoder()")
    else()
        string(REPLACE
            "    virtual void dumpConstant(std::string& result, int k, bool detailed) const;"
            "${REXEC_ENCODE_HOOK}${REXEC_NL}    virtual void dumpConstant(std::string& result, int k, bool detailed) const;"
            REXEC_BB_H_PATCHED
            "${REXEC_BB_H}")

        if(REXEC_BB_H_PATCHED STREQUAL REXEC_BB_H)
            message(WARNING "rexec: could not locate dumpConstant() anchor in ${REXEC_LUAU_BB_HEADER}")
        else()
            set(REXEC_BB_H "${REXEC_BB_H_PATCHED}")
            file(WRITE "${REXEC_LUAU_BB_HEADER}" "${REXEC_BB_H}")
            message(STATUS "rexec: added BytecodeBuilder::encode hook to ${REXEC_LUAU_BB_HEADER}")
        endif()
    endif()

    # -----------------------------------------------------------------------
    # BytecodeBuilder.cpp: call the hook before writing the instructions
    # -----------------------------------------------------------------------
    file(READ "${REXEC_LUAU_BB_SOURCE}" REXEC_BB_SRC)

    if(REXEC_BB_SRC MATCHES "encode\\(insns\\.data\\(\\)")
        message(STATUS "rexec: BytecodeBuilder::encode hook already wired")
    else()
        string(REPLACE
            "    writeVarInt(ss, uint32_t(insns.size()));"
            "    writeVarInt(ss, uint32_t(insns.size()));${REXEC_NL}${REXEC_NL}    if (!insns.empty())${REXEC_NL}        encode(insns.data(), insns.size());"
            REXEC_BB_SRC_PATCHED
            "${REXEC_BB_SRC}")

        if(REXEC_BB_SRC_PATCHED STREQUAL REXEC_BB_SRC)
            message(WARNING "rexec: could not locate instruction emit in ${REXEC_LUAU_BB_SOURCE}")
        else()
            file(WRITE "${REXEC_LUAU_BB_SOURCE}" "${REXEC_BB_SRC_PATCHED}")
            message(STATUS "rexec: wired BytecodeBuilder::encode into ${REXEC_LUAU_BB_SOURCE}")
        endif()
    endif()

    # -----------------------------------------------------------------------
    # Compiler.h: forward declaration + encoder parameter on Luau::compile
    # -----------------------------------------------------------------------
    file(READ "${REXEC_LUAU_COMPILER_HDR}" REXEC_CP_H)

    if(REXEC_CP_H MATCHES "class BytecodeEncoder;")
        message(STATUS "rexec: BytecodeEncoder forward declaration already present")
    else()
        string(REPLACE
            "class BytecodeBuilder;"
            "class BytecodeBuilder;${REXEC_NL}class BytecodeEncoder;"
            REXEC_CP_H_PATCHED
            "${REXEC_CP_H}")

        if(REXEC_CP_H_PATCHED STREQUAL REXEC_CP_H)
            message(WARNING "rexec: could not locate BytecodeBuilder forward declaration in ${REXEC_LUAU_COMPILER_HDR}")
        else()
            set(REXEC_CP_H "${REXEC_CP_H_PATCHED}")
            message(STATUS "rexec: added BytecodeEncoder forward declaration to ${REXEC_LUAU_COMPILER_HDR}")
        endif()
    endif()

    if(REXEC_CP_H MATCHES "BytecodeEncoder\\* encoder = nullptr")
        message(STATUS "rexec: Luau::compile encoder parameter already present")
    else()
        string(REPLACE
            "    const ParseOptions& parseOptions = {}${REXEC_NL});"
            "    const ParseOptions& parseOptions = {},${REXEC_NL}    BytecodeEncoder* encoder = nullptr${REXEC_NL});"
            REXEC_CP_H_PATCHED
            "${REXEC_CP_H}")

        if(REXEC_CP_H_PATCHED STREQUAL REXEC_CP_H)
            message(WARNING "rexec: could not locate Luau::compile declaration in ${REXEC_LUAU_COMPILER_HDR}")
        else()
            set(REXEC_CP_H "${REXEC_CP_H_PATCHED}")
            message(STATUS "rexec: added encoder parameter to Luau::compile in ${REXEC_LUAU_COMPILER_HDR}")
        endif()
    endif()

    file(WRITE "${REXEC_LUAU_COMPILER_HDR}" "${REXEC_CP_H}")

    # -----------------------------------------------------------------------
    # Compiler.cpp: accept the encoder and hand it to the builder
    # -----------------------------------------------------------------------
    file(READ "${REXEC_LUAU_COMPILER_SRC}" REXEC_CP_SRC)

    if(REXEC_CP_SRC MATCHES "setEncoder\\(encoder\\)")
        message(STATUS "rexec: Luau::compile already forwards the encoder")
    else()
        string(REPLACE
            "std::string compile(const std::string& source, const CompileOptions& options, const ParseOptions& parseOptions)"
            "std::string compile(const std::string& source, const CompileOptions& options, const ParseOptions& parseOptions, BytecodeEncoder* encoder)"
            REXEC_CP_SRC_PATCHED
            "${REXEC_CP_SRC}")

        string(REPLACE
            "        BytecodeBuilder bcb;"
            "        BytecodeBuilder bcb;${REXEC_NL}        bcb.setEncoder(encoder);"
            REXEC_CP_SRC_PATCHED
            "${REXEC_CP_SRC_PATCHED}")

        if(REXEC_CP_SRC_PATCHED STREQUAL REXEC_CP_SRC)
            message(WARNING "rexec: could not patch Luau::compile in ${REXEC_LUAU_COMPILER_SRC}")
        else()
            file(WRITE "${REXEC_LUAU_COMPILER_SRC}" "${REXEC_CP_SRC_PATCHED}")
            message(STATUS "rexec: wired encoder through Luau::compile in ${REXEC_LUAU_COMPILER_SRC}")
        endif()
    endif()
else()
    message(WARNING "rexec: Luau Bytecode/Compiler sources not found under ${REXEC_LUAU_DIR}")
endif()

# ---------------------------------------------------------------------------
# Dependencies: xxHash + zstd (static)
# ---------------------------------------------------------------------------
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

# xxHash (CMake lives under build/cmake in v0.8.4+)
set(XXHASH_BUILD_XXHSUM OFF CACHE BOOL "" FORCE)

FetchContent_Declare(xxhash
    GIT_REPOSITORY "https://github.com/Cyan4973/xxHash.git"
    GIT_TAG        "v0.8.4"
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  "build/cmake"
)
FetchContent_MakeAvailable(xxhash)

# zstd (static, no CLI/tests/contrib)
set(ZSTD_BUILD_PROGRAMS        OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS           OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_CONTRIB         OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED          OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC          ON  CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT        OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT   OFF CACHE BOOL "" FORCE)

FetchContent_Declare(zstd
    GIT_REPOSITORY "https://github.com/facebook/zstd.git"
    GIT_TAG        "v1.6.0"
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  "build/cmake"
)
FetchContent_MakeAvailable(zstd)

# ---------------------------------------------------------------------------
# RBX signer (Blake3 portable backend + signature solver)
# ---------------------------------------------------------------------------
set(REXEC_SIGNER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Include/RBX/signer")

add_library(rexec_signer STATIC
    "${REXEC_SIGNER_DIR}/bits.cpp"
    "${REXEC_SIGNER_DIR}/solver.cpp"
    "${REXEC_SIGNER_DIR}/signer.cpp"
    "${REXEC_SIGNER_DIR}/blake3/blake3.c"
    "${REXEC_SIGNER_DIR}/blake3/blake3_dispatch.c"
    "${REXEC_SIGNER_DIR}/blake3/blake3_portable.c"
)

target_include_directories(rexec_signer PUBLIC
    "${REXEC_SIGNER_DIR}"
)

# signer.h/solver.h use std::span, std::popcount/countl_zero and defaulted
# comparisons, so the signer (and anything linking it) needs C++20.
target_compile_features(rexec_signer PUBLIC cxx_std_20)

# Only the portable Blake3 sources are vendored, so pin dispatch to the portable
# path instead of referencing the missing SSE2/SSE4.1/AVX2/AVX-512 objects.
target_compile_definitions(rexec_signer PRIVATE
    BLAKE3_NO_SSE2
    BLAKE3_NO_SSE41
    BLAKE3_NO_AVX2
    BLAKE3_NO_AVX512
)

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
# Glob sources under Source/ and headers under Include/ so new files are picked
# up without editing this file. CONFIGURE_DEPENDS re-globs during the build.
file(GLOB_RECURSE REXEC_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/*.cpp"
)

file(GLOB_RECURSE REXEC_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Include/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Include/*.hpp"
)

add_executable(rexec
    ${REXEC_SOURCES}
    ${REXEC_HEADERS}
)

target_include_directories(rexec PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Include"
)

target_link_libraries(rexec PRIVATE
    rexec_signer
    xxhash
    libzstd_static
    Luau.Compiler
    Luau.VM
    Luau.Ast
    Luau.Common
)

# ---------------------------------------------------------------------------
# clangd: mirror compile_commands.json into the source root
# ---------------------------------------------------------------------------
# clangd only auto-discovers compile_commands.json in the file's directory,
# its parents, and a "build" subdirectory. Our DB lives in Build/clang-cl, so
# copy it to the repo root where every clangd build/version will find it.
if(CMAKE_EXPORT_COMPILE_COMMANDS AND CMAKE_GENERATOR MATCHES "Ninja|Makefiles")
    add_custom_target(rexec_compile_commands ALL
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_BINARY_DIR}/compile_commands.json"
            "${CMAKE_SOURCE_DIR}/compile_commands.json"
        COMMENT "Updating compile_commands.json in the source root for clangd"
        VERBATIM
    )
endif()

# ---------------------------------------------------------------------------
# clangd: .clangd carries the project include path for headers
# ---------------------------------------------------------------------------
# Headers are not in compile_commands.json, so clangd synthesizes a command for
# them from the nearest translation unit. For Include/* that TU is a
# rexec_signer source, which only knows the signer include dir -- so
# <xxhash.h>, <zstd.h> and <Luau/...> all fail to resolve inside headers even
# though they resolve in every .cpp. Force the full include path into every
# compile command so headers behave like sources.
#
# Regenerate on each configure so the FetchContent paths stay correct.
set(REXEC_CLANGD_INCLUDE_FLAGS "")
foreach(_inc
        "${CMAKE_CURRENT_SOURCE_DIR}/Include"
        "${REXEC_SIGNER_DIR}"
        "${xxhash_SOURCE_DIR}"
        "${zstd_SOURCE_DIR}/lib"
        "${REXEC_LUAU_DIR}/Compiler/include"
        "${REXEC_LUAU_DIR}/Ast/include"
        "${REXEC_LUAU_DIR}/Common/include"
        "${REXEC_LUAU_DIR}/Bytecode/include"
        "${REXEC_LUAU_DIR}/VM/include")
    string(APPEND REXEC_CLANGD_INCLUDE_FLAGS "    - -I${_inc}\n")
endforeach()

file(WRITE "${CMAKE_CURRENT_SOURCE_DIR}/.clangd"
"# Generated by CMake -- edit CMakeLists.txt, not this file.\n"
"#\n"
"# compile_commands.json is copied to the repository root by the clang-cl\n"
"# build (target: rexec_compile_commands), so clangd finds it on its own.\n"
"CompileFlags:\n"
"  Remove:\n"
"    - /d2ssa-pre-\n"
"    - /MP\n"
"  # Headers get a synthesized command from a nearby TU; these keep that\n"
"  # command complete. -std is deliberately not forced here: CMake emits the\n"
"  # right standard per target (Luau/Blake3 C++17, signer C++20).\n"
"  Add:\n"
"${REXEC_CLANGD_INCLUDE_FLAGS}"
"\n"
"Diagnostics:\n"
"  UnusedIncludes: None\n"
"\n"
"Index:\n"
"  Background: Build\n"
)

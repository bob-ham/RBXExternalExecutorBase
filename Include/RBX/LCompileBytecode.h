// LCompileBytecode.h
// luau_compilebytecode: compile -> sign -> compress.
#pragma once
#include "Luau/Bytecode.h"
#define XXH_INLINE_ALL

#include <string>
#include <vector>
#include <utility>

#include <xxhash.h>
#include <zstd.h>

#include <Luau/BytecodeBuilder.h>
#include <Luau/BytecodeUtils.h>
#include <Luau/Compiler.h>

#include "signer/include/signer.h"

/*
 * Scales every opcode byte in place by 227 (mod 256). 227 is odd, so the
 * transform is invertible; the loader needs the inverse, 203.
 */
class BytecodeEncoder : public Luau::BytecodeEncoder {
    /*
     * @in-> data:  instruction words of one proto, mutated in place.
     * @in-> count: number of 32-bit words in data.
     */
    inline void encode(uint32_t* data, size_t count) override {
        for (auto i = 0ul; i < count;) {
            auto& OpCode = *reinterpret_cast<std::uint8_t*>(data + i);
            i += Luau::getOpLength(LuauOpcode(OpCode));
            OpCode *= 227;
        }
    };
};

namespace {
  /* Blob layout: 'RSB1' | uncompressed size (u32) | zstd payload. */
  static constexpr uint8_t BYTECODE_SIGNATURE[4] = {'R', 'S', 'B', '1'};
  static constexpr uint8_t BYTECODE_HASH_MULTIPLIER = 41;
  static constexpr uint32_t BYTECODE_HASH_SEED = 42u;

  static signing::signer &GetSigner() {
    static signing::signer Signer;
    return Signer;
  }

  /*
   * Compresses the bytecode, then XOR-obfuscates the whole blob with an xxh32
   * key derived from it. Returns "" if zstd fails.
   *
   * @in-> bytecode: signed bytecode to compress.
   */
  static std::string Compress(const std::string &bytecode) {
    const auto MaxSize = ZSTD_compressBound(bytecode.size());
    auto Buffer = std::vector<char>(MaxSize + 8);

    memcpy(&Buffer[0], BYTECODE_SIGNATURE, 4);

    const auto Size = static_cast<uint32_t>(bytecode.size());
    memcpy(&Buffer[4], &Size, sizeof(Size));

    const auto compressed_size =
        ZSTD_compress(&Buffer[8], MaxSize, bytecode.data(), bytecode.size(),
                      ZSTD_maxCLevel());
    if (ZSTD_isError(compressed_size))
      return "";

    const auto FinalSize = compressed_size + 8;
    Buffer.resize(FinalSize);

    const auto HashKey = XXH32(Buffer.data(), FinalSize, BYTECODE_HASH_SEED);
    const auto Bytes = reinterpret_cast<const uint8_t *>(&HashKey);

    for (auto i = 0u; i < FinalSize; ++i)
      Buffer[i] ^= (Bytes[i % 4] + i * BYTECODE_HASH_MULTIPLIER) & 0xFF;

    return std::string(Buffer.data(), FinalSize);
  }

  /*
   * Signs the raw bytecode and returns the compressed blob. Returns "" for
   * empty input.
   *
   * @in-> bytecode: unsigned Luau bytecode.
   */
  static std::string SignBytecode(const std::string &bytecode) {
    if (bytecode.empty())
      return "";

    std::span<const uint8_t> input(
        reinterpret_cast<const uint8_t *>(bytecode.data()), bytecode.size());

    auto signed_bytes = GetSigner().sign(input);
    std::string signed_str(reinterpret_cast<const char *>(signed_bytes.data()),
                           signed_bytes.size());
    return Compress(signed_str);
  }

  /*
   * Compiles, signs and compresses Source.
   *
   * @in-> source: Luau source text.
   *
   * Returns {true, payload} on success and {false, error message} when the
   * compiler reports an error.
   */
  static std::pair<bool, std::string> Compile(const std::string &source) {
    BytecodeEncoder encoder{};
    static const char *CommonGlobals[] = {
        "Game",      "Workspace", "game",   "plugin",  "script",  "shared",
        "workspace", "_G",        "_ENV",   "task",    "bit32",   "buffer",
        "debug",     "warn",      "typeof", "getfenv", "setfenv", nullptr};

    Luau::CompileOptions options;
    options.debugLevel = 2;
    options.optimizationLevel = 0;
    options.typeInfoLevel = 0;
    options.coverageLevel = 0;
    options.mutableGlobals = CommonGlobals;
    options.vectorLib = "Vector3";
    options.vectorCtor = "new";
    options.vectorType = "Vector3";

    const std::string bytecode = Luau::compile(source, options, {}, &encoder);

    if (bytecode.empty() || bytecode[0] == '\0') {
      std::string error_message = bytecode;
      error_message.erase(
          std::remove(error_message.begin(), error_message.end(), '\0'),
          error_message.end());
      return {false, error_message};
    }

    return {true, SignBytecode(bytecode)};
  }

} // namespace

inline std::pair<bool, std::string> luau_compilebytecode(const std::string& Source) {
  return Compile(Source);
}
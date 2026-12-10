#include "storage/codec.hpp"

#include <zstd.h>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <memory>

namespace sutra::storage {
namespace {

struct FreeC {
  void operator()(ZSTD_CCtx* c) const { ZSTD_freeCCtx(c); }
};
struct FreeD {
  void operator()(ZSTD_DCtx* d) const { ZSTD_freeDCtx(d); }
};

std::size_t check(std::size_t rc) {
  if (ZSTD_isError(rc)) throw CodecError{std::string{"zstd: "} + ZSTD_getErrorName(rc)};
  return rc;
}

}  // namespace

std::vector<unsigned char> compress(std::string_view data, int level) {
  thread_local const std::unique_ptr<ZSTD_CCtx, FreeC> ctx{ZSTD_createCCtx()};
  ZSTD_CCtx_reset(ctx.get(), ZSTD_reset_session_and_parameters);
  check(ZSTD_CCtx_setParameter(ctx.get(), ZSTD_c_compressionLevel, level));
  std::vector<unsigned char> out(ZSTD_compressBound(data.size()));
  out.resize(check(ZSTD_compress2(ctx.get(), out.data(), out.size(), data.data(), data.size())));
  return out;
}

std::string decompress(std::span<const unsigned char> blob, std::size_t max_out) {
  thread_local const std::unique_ptr<ZSTD_DCtx, FreeD> ctx{ZSTD_createDCtx()};
  ZSTD_DCtx_reset(ctx.get(), ZSTD_reset_session_only);

  std::string out;
  ZSTD_inBuffer in{blob.data(), blob.size(), 0};
  std::size_t pending = 1;  // non-zero until a frame is fully decoded
  while (in.pos < in.size || pending != 0) {
    if (out.size() >= max_out) throw CodecError{"zstd: output exceeds limit"};
    const std::size_t old = out.size();
    out.resize(std::min(max_out, old + std::max<std::size_t>(ZSTD_DStreamOutSize(), old)));
    ZSTD_outBuffer o{out.data() + old, out.size() - old, 0};
    const std::size_t in_before = in.pos;
    pending = check(ZSTD_decompressStream(ctx.get(), &o, &in));
    out.resize(old + o.pos);
    if (pending != 0 && in.pos == in.size && in_before == in.pos && o.pos == 0)
      throw CodecError{"zstd: truncated frame"};
  }
  return out;
}

std::string encode_items(const nlohmann::json& items, std::size_t max_bytes) {
  // Invalid UTF-8 (e.g. a non-UTF-8 HTTP body) becomes U+FFFD instead of throwing.
  const auto dump = [](const nlohmann::json& j) {
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
  };
  std::string all = dump(items);
  if (all.size() <= max_bytes || !items.is_array()) return all;

  const std::string marker =
      dump(nlohmann::json{{"_truncated", true}, {"totalItems", items.size()}});
  std::string out = "[";
  for (const auto& item : items) {
    std::string s = dump(item);
    // room for this item, a comma, the marker and the closing bracket
    if (out.size() + s.size() + 1 + marker.size() + 1 > max_bytes) break;
    out += s;
    out += ',';
  }
  out += marker;
  out += ']';
  return out;
}

std::string encode_items(const nlohmann::json& items) {
  static const std::size_t max = [] {
    std::size_t v = 4u << 20;
    if (const char* e = std::getenv("SUTRA_MAX_RUN_DATA_BYTES")) {
      const std::string_view s{e};
      std::from_chars(s.data(), s.data() + s.size(), v);  // unparsable: keep default
    }
    return v;
  }();
  return encode_items(items, max);
}

}  // namespace sutra::storage

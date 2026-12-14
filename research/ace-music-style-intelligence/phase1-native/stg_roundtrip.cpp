// stg_roundtrip <fixture.txt> <out.stg> <decoded.txt>: fixture -> repo writer -> repo validator -> research preflight
// -> research decoder -> decoded fixture. Prints one JSON line with each verdict. Research-only.
#include <iostream>
#include "fixture_io.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"
#include "stg_decode.h"
#include "strict_preflight.h"

int main(int argc, char** argv) {
    if (argc != 4) { std::cerr << "usage: stg_roundtrip <fixture.txt> <out.stg> <decoded.txt>\n"; return 2; }
    CanonicalStyle g; std::string err;
    auto out = [&](const char* stage, const std::string& msg) { std::cout << "{\"stage\": \"" << stage << "\", \"ok\": " << (msg.empty() ? "true" : "false") << ", \"message\": \"" << msg << "\"}\n"; return msg.empty() ? 0 : 1; };
    if (!loadFixture(argv[1], g, err)) return out("load", err);
    if (auto ve = validateCanonicalStyle(g); !ve.empty()) return out("canonical", ve.front());
    if (auto sp = research::phase1::strictPreflight(g); !sp.empty()) return out("preflight", sp.front());
    auto b = buildStructuralStg(g);
    if (!b.ok()) return out("writer", b.message);
    if (auto v = validateNativeStg(b.bytes, true); !v.ok()) return out("validator", v.error);
    std::ofstream(argv[2], std::ios::binary) << b.bytes;
    auto d = research::phase1::decodeStg(b.bytes);
    if (!d.ok) return out("decode", d.error);
    std::ofstream(argv[3]) << dumpFixture(d.style);
    return out("all", "");
}

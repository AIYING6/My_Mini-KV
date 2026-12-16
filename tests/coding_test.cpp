#include <cstdlib>
#include <string>
#include <string_view>

#include "minikv/coding.h"
#include "test_support.h"

int main() {
    std::string encoded;
    minikv::coding::PutFixed16(&encoded, 0x1234U);
    minikv::coding::PutFixed32(&encoded, 0x89ABCDEFU);
    minikv::coding::PutFixed64(&encoded, 0x0123456789ABCDEFULL);
    minikv::coding::PutLengthPrefixed(&encoded, "cat");

    std::uint16_t value16 = 0U;
    std::uint32_t value32 = 0U;
    std::uint64_t value64 = 0U;
    MINIKV_CHECK(minikv::coding::DecodeFixed16(encoded, 0U, &value16));
    MINIKV_CHECK(minikv::coding::DecodeFixed32(encoded, 2U, &value32));
    MINIKV_CHECK(minikv::coding::DecodeFixed64(encoded, 6U, &value64));
    MINIKV_CHECK(value16 == 0x1234U);
    MINIKV_CHECK(value32 == 0x89ABCDEFU);
    MINIKV_CHECK(value64 == 0x0123456789ABCDEFULL);

    std::size_t offset = 14U;
    std::string_view value;
    MINIKV_CHECK(minikv::coding::ReadLengthPrefixed(encoded, &offset, &value).ok());
    MINIKV_CHECK(value == "cat");
    MINIKV_CHECK(offset == encoded.size());

    std::string truncated = encoded.substr(0U, encoded.size() - 1U);
    offset = 14U;
    MINIKV_CHECK(!minikv::coding::ReadLengthPrefixed(truncated, &offset, &value).ok());
    return EXIT_SUCCESS;
}

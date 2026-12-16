#include <cstdlib>

#include "minikv/write_batch.h"
#include "test_support.h"

int main() {
    minikv::WriteBatch batch;
    MINIKV_CHECK(batch.empty());
    MINIKV_CHECK(batch.Put("a", "1").ok());
    MINIKV_CHECK(batch.Delete("b").ok());
    MINIKV_CHECK(batch.size() == 2U);
    MINIKV_CHECK(batch.operations()[0].type == minikv::ValueType::kPut);
    MINIKV_CHECK(batch.operations()[1].type == minikv::ValueType::kDelete);
    MINIKV_CHECK(!batch.Put("", "x").ok());
    batch.Clear();
    MINIKV_CHECK(batch.empty());
    return EXIT_SUCCESS;
}

#include "minikv/compaction_picker.h"
#include "test_support.h"

int main() {
    using namespace minikv;

    Version version({
        {1, 0, 100, 1, 2, "a", "d"},
        {2, 0, 100, 3, 4, "c", "f"},
        {3, 1, 200, 1, 4, "b", "e"},
    });
    CompactionPicker picker({4, 2, 1024, 10});
    const auto plan = picker.Pick(version);
    MINIKV_CHECK(plan.has_value());
    MINIKV_CHECK(plan->source_level == 0U);
    MINIKV_CHECK(plan->source_inputs.size() == 2U);
    MINIKV_CHECK(plan->target_inputs.size() == 1U);
    return 0;
}

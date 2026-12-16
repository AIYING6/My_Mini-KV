#include "minikv/fault_injection.h"
#include "test_support.h"

int main() {
    auto& injector = minikv::FaultInjector::Instance();
    injector.Clear();
    MINIKV_CHECK(injector.Check("x").ok());
    injector.Enable("x");
    MINIKV_CHECK(!injector.Check("x").ok());
    injector.Disable("x");
    MINIKV_CHECK(injector.Check("x").ok());
    return 0;
}

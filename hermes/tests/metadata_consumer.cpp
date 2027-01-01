#include "meta_only.h"
#include "purehermes/purehermes.h"

int main() {
    purehermes::HookPlan plan(purehermes_generated::metadata());
    plan.on_return(purehermes_generated::updater, [](purehermes::ReturnContext&) {});
    plan.map_literal(purehermes_generated::title, "+2");
    auto result = plan.install({}, {});
    return result.state == purehermes::InstallState::unsupported ? 0 : 1;
}

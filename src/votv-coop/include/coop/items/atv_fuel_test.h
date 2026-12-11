// coop/items/atv_fuel_test.h -- env-gated two-copy check of a client's ATV refuel and repair (VOTVCOOP_ATV_FUEL_TEST=1).
#pragma once
namespace coop::atv_fuel_test {
void Tick();   // game thread, per pump tick; does nothing unless the variable is set
}

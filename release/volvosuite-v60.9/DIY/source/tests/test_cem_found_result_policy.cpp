#include "CemFoundResultPolicy.h"

static_assert(cem_found_result::reveal_saved_id1(false, false),
              "verified session result survives checked teardown");
static_assert(!cem_found_result::live_confirmed(false, false),
              "released session is not a current live-module claim");
static_assert(cem_found_result::current_result_visible(false, false),
              "a just-completed run stays visible after CAN release");
static_assert(!cem_found_result::current_result_visible(true, false),
              "an unprobed saved result is not the current CEM result");
static_assert(cem_found_result::current_result_visible(true, true),
              "a matching live ID1 can display a saved result");
static_assert(cem_found_result::reveal_saved_id1(false, false),
              "rebooted committed result stays readable as saved data");
static_assert(cem_found_result::reveal_saved_id1(true, true),
              "fresh matching Identify permits saved result");
static_assert(!cem_found_result::reveal_saved_id1(true, false),
              "different identified module overrides old session result");
static_assert(cem_found_result::ram_pin_matches_current(false, 1, 0,
              "ID1000000196554", false, ""),
              "offline RAM result remains a saved session result");
static_assert(cem_found_result::ram_pin_matches_current(true, 1, 1,
              "ID1000000196554", true, "ID1000000196554"),
              "fresh same-ID1 Identify retains RAM PIN");
static_assert(!cem_found_result::ram_pin_matches_current(true, 1, 1,
              "ID1000000196554", true, "ID1000004951341"),
              "same-part physical swap clears RAM PIN");
static_assert(!cem_found_result::ram_pin_matches_current(true, 1, 1,
              "ID1000000196554", false, ""),
              "missing fresh fingerprint cannot bind RAM PIN");
static_assert(!cem_found_result::ram_pin_matches_current(true, 1, 1,
              "MANUAL-UNIT", true, "ID1000000196554"),
              "manual label alone cannot bind a newly identified unit");

constexpr cem_found_result::DepthBinding depth_found{
    23456789u, "ID1000000196554", 77u, "P1-DEPTH-S2", 1234u};
static_assert(cem_found_result::depth_memory_handoff_matches(depth_found,
              depth_found, 23456789u, true, "ID1000000196554"),
              "any nonzero P1 part may hand off a fully bound depth Found PIN");
static_assert(!cem_found_result::depth_memory_handoff_matches(depth_found,
              depth_found, 23456789u, true, "ID1000004951341"),
              "same-part physical module swap blocks automatic PIN handoff");
static_assert(!cem_found_result::depth_memory_handoff_matches(depth_found,
              {23456789u, "ID1000000196554", 78u, "P1-DEPTH-S2", 1234u},
              23456789u, true, "ID1000000196554"),
              "different depth session blocks automatic PIN handoff");
static_assert(!cem_found_result::depth_memory_handoff_matches(depth_found,
              {23456789u, "ID1000000196554", 77u, "P1-DEPTH-S2", 1235u},
              23456789u, true, "ID1000000196554"),
              "different search profile blocks automatic PIN handoff");
static_assert(!cem_found_result::depth_memory_handoff_matches(depth_found,
              depth_found, 23456789u, false, "ID1000000196554"),
              "unrepeated live identity blocks automatic PIN handoff");
static_assert(!cem_found_result::depth_memory_handoff_matches(
              {23456789u, "MANUAL-UNIT", 77u, "P1-DEPTH-S2", 1234u},
              {23456789u, "MANUAL-UNIT", 77u, "P1-DEPTH-S2", 1234u},
              23456789u, true, "ID1000000196554"),
              "manual label cannot substitute for physical ID1 evidence");

int main() { return 0; }

#include "Test.h"
#include "core/CaptureState.h"

using namespace lc;
using S = CaptureState;

TEST(state_normal_game_lifecycle_is_allowed) {
    CHECK(IsTransitionAllowed(S::Disabled, S::WaitingForGame));
    CHECK(IsTransitionAllowed(S::WaitingForGame, S::Initializing));
    CHECK(IsTransitionAllowed(S::Initializing, S::Buffering));
    CHECK(IsTransitionAllowed(S::Buffering, S::Paused));
    CHECK(IsTransitionAllowed(S::Paused, S::Buffering));
    CHECK(IsTransitionAllowed(S::Buffering, S::Stopping));
    CHECK(IsTransitionAllowed(S::Stopping, S::WaitingForGame));
    CHECK(IsTransitionAllowed(S::Stopping, S::Disabled));
}

TEST(state_session_states_cannot_jump_to_idle_or_disabled) {
    CHECK(!IsTransitionAllowed(S::Buffering, S::Disabled));
    CHECK(!IsTransitionAllowed(S::Buffering, S::Idle));
    CHECK(!IsTransitionAllowed(S::Paused, S::Disabled));
    CHECK(!IsTransitionAllowed(S::Buffering, S::WaitingForGame));
}

TEST(state_cannot_buffer_without_initializing) {
    CHECK(!IsTransitionAllowed(S::Disabled, S::Buffering));
    CHECK(!IsTransitionAllowed(S::WaitingForGame, S::Buffering));
    CHECK(!IsTransitionAllowed(S::Idle, S::Buffering));
    CHECK(!IsTransitionAllowed(S::Error, S::Buffering));
}

TEST(state_error_recovery_paths) {
    CHECK(IsTransitionAllowed(S::Initializing, S::Error));
    CHECK(IsTransitionAllowed(S::Buffering, S::Error));
    CHECK(IsTransitionAllowed(S::Error, S::Initializing));
    CHECK(IsTransitionAllowed(S::Error, S::Disabled));
    CHECK(IsTransitionAllowed(S::Error, S::WaitingForGame));
}

TEST(state_self_transitions_rejected) {
    for (int i = 0; i <= static_cast<int>(S::Error); ++i)
        CHECK(!IsTransitionAllowed(static_cast<S>(i), static_cast<S>(i)));
}

TEST(state_session_ownership) {
    CHECK(StateHasSession(S::Buffering));
    CHECK(StateHasSession(S::Paused));
    CHECK(StateHasSession(S::Initializing));
    CHECK(!StateHasSession(S::Disabled));
    CHECK(!StateHasSession(S::WaitingForGame));
    CHECK(!StateHasSession(S::Error));
    CHECK(!StateHasSession(S::Idle));
}

TEST(state_names_and_labels) {
    CHECK_EQ(std::wstring(CaptureStateName(S::WaitingForGame)), std::wstring(L"WAITING_FOR_GAME"));
    CHECK_EQ(std::wstring(CaptureStateName(S::Buffering)), std::wstring(L"BUFFERING"));
    CHECK_EQ(std::wstring(CaptureStateLabel(S::Paused)), std::wstring(L"Capture paused"));
    CHECK_EQ(std::wstring(CaptureStateLabel(S::Error)), std::wstring(L"Capture error"));
    CHECK_EQ(std::wstring(CaptureStateLabel(S::Disabled)), std::wstring(L"Disabled"));
}

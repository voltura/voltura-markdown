#pragma once
#ifndef VMD_TESTING
#error "Synthetic keyboard state belongs only in the verification build"
#endif

// Windows can initialize a private desktop's message queue with modifiers
// already held. Synthetic WM_CHAR tests must specify their own modifiers.
// SetKeyboardState affects this test thread's queue, never global input.
class TestKeyboard {
    BYTE previous[256]{};
    bool captured = false;

  public:
    TestKeyboard() {
        BYTE neutral[256]{};
        captured = GetKeyboardState(previous) && SetKeyboardState(neutral);
    }
    ~TestKeyboard() {
        if (captured)
            SetKeyboardState(previous);
    }
    TestKeyboard(const TestKeyboard &) = delete;
    TestKeyboard &operator=(const TestKeyboard &) = delete;
};

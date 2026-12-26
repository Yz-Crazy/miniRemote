#pragma once

#include "api/Connection.h"

namespace remote {

class InputAuthorization final {
public:
    void grantLocal(bool keyboard)
    {
        local_ = keyboard ? Grant::KeyboardAndMouse : Grant::Mouse;
        sessionInput_ = true;
        sessionKeyboard_ = keyboard;
    }

    void revokeLocal()
    {
        local_ = Grant::None;
    }

    void setSession(bool input, bool keyboard)
    {
        setSession(ControlGrant{input, keyboard});
    }

    void setSession(const ControlGrant &grant)
    {
        sessionInput_ = grant.mouse;
        sessionKeyboard_ = grant.mouse && grant.keyboard;
    }

    void revokeSession()
    {
        sessionInput_ = false;
        sessionKeyboard_ = false;
    }

    void restoreLocal()
    {
        sessionInput_ = local_ != Grant::None;
        sessionKeyboard_ = local_ == Grant::KeyboardAndMouse;
    }

    bool localInputAllowed() const { return local_ != Grant::None; }
    bool localKeyboardAllowed() const { return local_ == Grant::KeyboardAndMouse; }
    bool sessionInputAllowed() const { return sessionInput_; }
    bool sessionKeyboardAllowed() const { return sessionKeyboard_; }

private:
    enum class Grant { None, Mouse, KeyboardAndMouse };
    Grant local_ = Grant::None;
    bool sessionInput_ = false;
    bool sessionKeyboard_ = false;
};

} // namespace remote

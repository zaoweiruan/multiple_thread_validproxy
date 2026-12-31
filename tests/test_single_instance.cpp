#include <gtest/gtest.h>

#include <windows.h>

#include <string>

#include "platform/SingleInstance.h"

namespace {

class SingleInstanceTest : public ::testing::Test {
protected:
    void SetUp() override {
        scope_ = L"gtest-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
                 std::to_wstring(::GetTickCount64()) + L"-" +
                 std::to_wstring(counter_++);
    }

    static unsigned long counter_;
    std::wstring scope_;
};

unsigned long SingleInstanceTest::counter_ = 0;

}  // namespace

TEST_F(SingleInstanceTest, DefaultNameIsGlobalAndStable) {
    EXPECT_EQ(platform::makeGuiInstanceMutexName(L""),
              L"Global\\Validproxy_Gui_SingleInstance");
}

TEST_F(SingleInstanceTest, ScopeIsSanitizedAndSuffixed) {
    EXPECT_EQ(platform::makeGuiInstanceMutexName(L"uitest-42"),
              L"Global\\Validproxy_Gui_SingleInstance_uitest-42");
    EXPECT_EQ(platform::makeGuiInstanceMutexName(L"a b\\c/d:e"),
              L"Global\\Validproxy_Gui_SingleInstance_a_b_c_d_e");
}

TEST_F(SingleInstanceTest, SecondGuardSeesAlreadyRunningAndReleaseReacquires) {
    const std::wstring name = platform::makeGuiInstanceMutexName(scope_);

    {
        platform::SingleInstanceGuard first(name);
        EXPECT_EQ(first.result(), platform::SingleInstanceResult::Acquired);
        EXPECT_TRUE(first.held());

        platform::SingleInstanceGuard second(name);
        EXPECT_EQ(second.result(), platform::SingleInstanceResult::AlreadyRunning);
        EXPECT_FALSE(second.held());

        first.release();
        EXPECT_FALSE(first.held());

        platform::SingleInstanceGuard third(name);
        EXPECT_EQ(third.result(), platform::SingleInstanceResult::Acquired);
    }

    // All handles closed: the mutex object is gone and can be acquired again.
    platform::SingleInstanceGuard fourth(name);
    EXPECT_EQ(fourth.result(), platform::SingleInstanceResult::Acquired);
}

TEST_F(SingleInstanceTest, EmptyMutexNameFailsWithoutHandle) {
    platform::SingleInstanceGuard guard;
    EXPECT_EQ(guard.acquire(L""), platform::SingleInstanceResult::Failed);
    EXPECT_EQ(guard.errorCode(), static_cast<DWORD>(ERROR_INVALID_NAME));
    EXPECT_FALSE(guard.held());
}

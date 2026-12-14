#include "H264LevelBridge.h"

#include <QCoreApplication>

#include <cstdio>

int main(int argc, char **argv)
{
    const QCoreApplication application(argc, argv);
    constexpr struct {
        const char *name;
        const char *local;
        const char *offer;
        int allowAsymmetry;
        int expectedLevel;
    } cases[]{
        {"high-5.1-both-ends", "640033", "640033", 0, 51},
        {"symmetric-answer-capped-at-4.2", "640033", "64002a", 0, 42},
        {"asymmetric-answer-advertises-local-5.1", "640033", "64002a", 1, 51},
        {"profile-mismatch", "640033", "42e033", 0, -1},
        {"invalid-offer", "640033", "64003x", 0, -1},
    };

    bool allPassed = true;
    for (const auto &testCase : cases) {
        const int actual = miniremoteM0H264AnswerLevel(testCase.local, testCase.offer,
                                                       testCase.allowAsymmetry);
        const bool passed = actual == testCase.expectedLevel;
        std::printf("%s %s local=%s offer=%s asymmetry=%d answer_level=%d expected_level=%d\n",
                    passed ? "PASS" : "FAIL", testCase.name, testCase.local, testCase.offer,
                    testCase.allowAsymmetry, actual, testCase.expectedLevel);
        allPassed &= passed;
    }
    return allPassed ? 0 : 1;
}

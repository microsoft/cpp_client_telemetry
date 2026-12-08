//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//

#import <XCTest/XCTest.h>

#include "common/Common.hpp"
#include "config/RuntimeConfig_Default.hpp"
#include "gtest/gtest.h"
#include "gmock/gmock.h"
#include "utils/Utils.hpp"

@interface iOSTestAppTests : XCTestCase

@end


class TestStatusLogger : public testing::EmptyTestEventListener
{
public:
    TestStatusLogger(iOSTestAppTests* tests) : m_tests(tests) {}
    virtual void OnTestStart(testing::TestInfo const& test) override
    {
        LOG_INFO("--- %s.%s", test.test_case_name(), test.name());
    }
    
    virtual void OnTestEnd(testing::TestInfo const& test) override
    {
        LOG_INFO("=== %s.%s [%s]", test.test_case_name(), test.name(), test.result()->Passed() ? "OK" : "FAILED");
        if(!test.result()->Passed())
        {
            XCTSourceCodeLocation *location = [[XCTSourceCodeLocation alloc] initWithFilePath:[NSString stringWithUTF8String:test.file()] lineNumber:test.line()];
            XCTSourceCodeContext *context = [[XCTSourceCodeContext alloc] initWithLocation:location];
            XCTIssue *issue = [[XCTIssue alloc] initWithType:XCTIssueTypeAssertionFailure compactDescription:[NSString stringWithUTF8String:test.test_case_name()] detailedDescription:nil sourceCodeContext:context associatedError:nil attachments:@[]];

            [m_tests recordIssue:issue];
        }
    }
private:
    iOSTestAppTests* m_tests;
};


@implementation iOSTestAppTests

- (void)setUp {
    NSArray *args = [[NSProcessInfo processInfo] arguments];
    
    int argc = static_cast<int>([args count]);
    std::vector<std::vector<char>> argStorage;
    std::vector<char*> argVector;
    argStorage.reserve(argc);
    argVector.reserve(argc + 1);
    for (NSString *arg in args) {
        const char* value = [arg UTF8String];
        argStorage.emplace_back(value, value + strlen(value) + 1);
        argVector.push_back(argStorage.back().data());
    }
    argVector.push_back(nullptr);

    ::testing::InitGoogleMock(&argc, argVector.data());
    TestStatusLogger* logger = new TestStatusLogger(self);
    auto googletest = ::testing::UnitTest::GetInstance();
    googletest->listeners().Append(logger);

    ILogConfiguration logConfig;
    RuntimeConfig_Default runtimeConfig(logConfig);
    PAL::initialize(runtimeConfig);
}

- (void)tearDown {
    PAL::shutdown();
}

- (void)testAll {
    XCTAssert(RUN_ALL_TESTS() == 0);
}

@end


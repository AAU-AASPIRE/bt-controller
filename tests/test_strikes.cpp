// What fails again and again in a batch (exec/strikes.h, plan D87).
#include "exec/strikes.h"

#include <gtest/gtest.h>

using exec::Strikes;

namespace
{
    Strikes::Time at(int seconds) { return Strikes::Time{} + std::chrono::seconds(seconds); }
}

TEST(Strikes, AResourceTwoUnitsInARowFailedOnGetsNoneMore)
{
    Strikes strikes;
    strikes.failed("truck", at(10));
    EXPECT_FALSE(strikes.out("truck")) << "once can be the unit's own";
    strikes.failed("other", at(11));
    EXPECT_FALSE(strikes.out("other")) << "each is counted for itself";
    strikes.failed("truck", at(20));
    EXPECT_TRUE(strikes.out("truck"));
    EXPECT_FALSE(strikes.out("other"));
    strikes.failed("", at(21));
    strikes.failed("", at(22));
    EXPECT_FALSE(strikes.out("")) << "a failure on nothing is no resource's";
}

TEST(Strikes, WhatItDidWellInBetweenEndsTheRow)
{
    Strikes strikes;
    strikes.failed("truck", at(10));
    strikes.worked("truck", at(15));
    strikes.failed("truck", at(20));
    EXPECT_FALSE(strikes.out("truck"));
    strikes.worked("truck", at(19)); // said when the unit ends, done before the failure
    strikes.failed("truck", at(30));
    EXPECT_TRUE(strikes.out("truck"));
}

TEST(Strikes, ThreeFailedUnitsInARowEndTheBatch)
{
    Strikes strikes;
    EXPECT_FALSE(strikes.ended(false));
    EXPECT_FALSE(strikes.ended(false));
    EXPECT_FALSE(strikes.ended(true));
    EXPECT_FALSE(strikes.ended(false));
    EXPECT_FALSE(strikes.ended(false));
    EXPECT_TRUE(strikes.ended(false));
}

// The controller's small helpers: identifiers in AAS API paths, and the configuration's ${VAR} expansion.

#include <gtest/gtest.h>

#include <cstdlib>

#include "controller_config.h"
#include "utils.h"

TEST(Base64url, EncodesWithoutPadding)
{
    EXPECT_EQ(bt_utils::base64urlEncode(""), "");
    EXPECT_EQ(bt_utils::base64urlEncode("f"), "Zg");
    EXPECT_EQ(bt_utils::base64urlEncode("fo"), "Zm8");
    EXPECT_EQ(bt_utils::base64urlEncode("foo"), "Zm9v");
    EXPECT_EQ(bt_utils::base64urlEncode("foobar"), "Zm9vYmFy");
}

TEST(Base64url, UsesTheUrlAlphabet)
{
    // "\xfb\xff\xbf" is "+/+/" in standard base64
    EXPECT_EQ(bt_utils::base64urlEncode("\xfb\xff\xbf\xfb\xff\xbf"), "-_-_-_-_");
    EXPECT_EQ(bt_utils::base64urlEncode("https://smartproductionlab.aau.dk/aas/FillingModule"),
              "aHR0cHM6Ly9zbWFydHByb2R1Y3Rpb25sYWIuYWF1LmRrL2Fhcy9GaWxsaW5nTW9kdWxl");
}

TEST(ExpandEnvVars, SubstitutesSetVariablesAndDefaults)
{
    ::setenv("BT_TEST_HOST", "basyx", 1);
    ::unsetenv("BT_TEST_PORT");
    EXPECT_EQ(expandEnvVars("http://${BT_TEST_HOST:-aas-env}:${BT_TEST_PORT:-8081}/x"), "http://basyx:8081/x");
    EXPECT_EQ(expandEnvVars("${BT_TEST_PORT}"), "");
    EXPECT_EQ(expandEnvVars("no variables"), "no variables");
}

TEST(ExpandEnvVars, RepeatedVariable)
{
    ::setenv("BT_TEST_HOST", "h", 1);
    EXPECT_EQ(expandEnvVars("${BT_TEST_HOST}/${BT_TEST_HOST}"), "h/h");
}

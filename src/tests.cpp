#include <format>
#include <print>
#include <source_location>
#include <stdexcept>
#include <string>

[[maybe_unused]]
static void assert_eq_impl(auto lv, auto rv, const char* lhs, const char* rhs,
                           std::source_location pos = std::source_location::current())
{
    if (lv != rv)
    {
        std::string msg;
        constexpr auto fmt = "Assertion failed at {}:{} : {} != {} : {} != {}";
        msg = std::format(fmt, pos.file_name(), pos.line(), lhs, rhs, lv, rv);
        std::println("{}", msg);
        throw std::runtime_error(msg);
    }
}
[[maybe_unused]]
static void assert_true_impl(const bool res, const char* expr,
                             std::source_location pos = std::source_location::current())
{
    if (!res)
    {
        std::string msg = std::format("Assertion failed at {}:{} : {} is false", pos.file_name(), pos.line(), expr);
        std::println("{}", msg);
        throw std::runtime_error(msg);
    }
}

#define ASSERT_EQ(lhs, rhs) assert_eq_impl((lhs), (rhs), #lhs, #rhs)
#define ASSERT_TRUE(expr) assert_true_impl((expr), #expr)

static void run_tests_or_die()
{
}

// NOLINTNEXTLINE(bugprone-exception-escape) for easy debugging
int main()
{
    run_tests_or_die();
    std::println("tests passed!");
    return 0;
}

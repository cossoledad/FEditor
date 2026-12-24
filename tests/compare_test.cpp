#include "file_compare.h"

#include <iostream>
#include <random>

#define CHECK(test) do { if (!(test)) { std::cerr << "Line " << __LINE__ << ": " #test "\n"; return 1; } } while (0)

Comparison Diff(const std::string& a, const std::string& b) {
    CompareText left, right;
    left.bytes = a;
    right.bytes = b;
    return CompareLines(std::move(left), std::move(right));
}

int main() {
    const std::wstring_view normal[]{L"one", L"two"};
    const std::wstring_view direct[]{L"--diff", L"--left-title", L"old", L"--", L"左 文件", L"右 文件"};
    const std::wstring_view svn[]{L"-u", L"-L", L"base", L"-L", L"working copy", L"a.tmp", L"b.txt"};
    const std::wstring_view invalid[]{L"--diff", L"file"};
    CHECK(!ParseCompareCommand(normal));
    CHECK(!ParseCompareCommand(invalid)->valid);
    const auto args = *ParseCompareCommand(direct);
    CHECK(args.valid && args.left == L"左 文件" && args.right == L"右 文件" && args.leftTitle == L"old");
    const auto external = *ParseCompareCommand(svn);
    CHECK(external.valid && external.left == L"a.tmp" && external.rightTitle == L"working copy");
    CHECK(Diff("", "").ExitCode() == 0 && Diff("a\n", "a").ExitCode() == 1);
    CHECK(Diff("a\r\nb", "a\nb").changes.size() == 1);
    const auto separated = Diff("a\nb\nc\nd\ne", "a\nc\nd\nf\ne");
    CHECK(separated.changes.size() == 2 && separated.rows == 6);
    CHECK(!separated.Row(1).right && !separated.Row(4).left);
    CHECK(separated.Row(2).right == 1 && separated.Row(5).left == 4);
    std::mt19937 rng(76543);
    const auto randomText = [&] {
        std::string s;
        for (auto i = rng() % 30; i; --i) {
            s += static_cast<char>('a' + rng() % 5);
            s += '\n';
        }
        return s;
    };
    for (int trial = 0; trial < 5000; ++trial) {
        const auto diff = Diff(randomText(), randomText());
        std::size_t i = 0, j = 0, same = 0;
        for (std::size_t index = 0; index < diff.rows; ++index) {
            const auto row = diff.Row(index);
            CHECK(row.left || row.right);
            if (row.left) CHECK(*row.left == i++);
            if (row.right) CHECK(*row.right == j++);
            if (!row.changed) {
                CHECK(row.left && row.right && diff.left.Line(*row.left) == diff.right.Line(*row.right));
                ++same;
            }
        }
        CHECK(i == diff.left.Size() && j == diff.right.Size());
        std::size_t lcs[31][31]{};
        for (std::size_t x = 1; x <= i; ++x)
            for (std::size_t y = 1; y <= j; ++y)
                lcs[x][y] = diff.left.Line(x - 1) == diff.right.Line(y - 1) ? lcs[x - 1][y - 1] + 1 :
                    std::max(lcs[x - 1][y], lcs[x][y - 1]);
        CHECK(same == lcs[i][j]);
    }
    const std::string a(2000, '\n');
    const std::string b(2000, '\r');
    const auto large = Diff(a + "anchor\n" + a, b + "anchor\n" + b);
    CHECK(large.changes.size() == 2 && !large.Row(2000).changed);
}

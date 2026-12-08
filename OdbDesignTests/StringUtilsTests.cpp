#include <gtest/gtest.h>
#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "str_utils.h"
#include "Fixtures/TestUtils.h"

using namespace Utils;
using namespace Odb::Test::Utils;

namespace Odb::Test
{
    // ---- in-place whitespace trims -------------------------------------

    TEST(StringUtilsTests, Trim_EmptyString_StaysEmpty)
    {
        std::string s;
        EXPECT_EQ(str_trim(s), "");
        EXPECT_EQ(str_ltrim(s), "");
        EXPECT_EQ(str_rtrim(s), "");
    }

    TEST(StringUtilsTests, Trim_InPlace_KnownVectors)
    {
        std::string l = "  hello  ";
        EXPECT_EQ(str_ltrim(l), "hello  ");

        std::string r = "  hello  ";
        EXPECT_EQ(str_rtrim(r), "  hello");

        std::string b = "  hello  ";
        EXPECT_EQ(str_trim(b), "hello");
    }

    TEST(StringUtilsTests, Trim_AllWhitespaceCharacters_SetCovered)
    {
        // std::isspace set: space, \t, \n, \v, \f, \r
        std::string s = " \t\n\v\f\r";
        EXPECT_EQ(str_trim(s), "");

        std::string mixed = "\t\ntrimmed\r\v\f";
        EXPECT_EQ(str_trim(mixed), "trimmed");
    }

    TEST(StringUtilsTests, Trim_HighBitByte_NotWhitespace)
    {
        // 0xB5 is not a whitespace char under the C locale and must survive
        std::string s = "\xB5keep\xB5";
        EXPECT_EQ(str_trim(s), "\xB5keep\xB5");
    }

    // ---- copying trims: source must stay untouched ----------------------

    TEST(StringUtilsTests, TrimCopy_KnownVectors_SourceUnchanged)
    {
        const std::string original = "  padded  ";
        EXPECT_EQ(str_ltrim_copy(original), "padded  ");
        EXPECT_EQ(str_rtrim_copy(original), "  padded");
        EXPECT_EQ(str_trim_copy(original), "padded");
        // the copy variants must leave the source string alone
        EXPECT_EQ(original, "  padded  ");
    }

    TEST(StringUtilsTests, TrimCopy_EmptyString_StaysEmpty)
    {
        const std::string empty;
        EXPECT_EQ(str_trim_copy(empty), "");
        EXPECT_EQ(str_ltrim_copy(empty), "");
        EXPECT_EQ(str_rtrim_copy(empty), "");
    }

    // ---- character-specific trims ---------------------------------------

    TEST(StringUtilsTests, TrimChar_KnownVectors)
    {
        EXPECT_EQ(str_trim_copy("---value---", '-'), "value");
        EXPECT_EQ(str_ltrim_copy("---value---", '-'), "value---");
        EXPECT_EQ(str_rtrim_copy("---value---", '-'), "---value");
        // only the exact character is trimmed
        EXPECT_EQ(str_trim_copy("xx-a-xx", 'x'), "-a-");
        // nothing to trim -> unchanged
        EXPECT_EQ(str_trim_copy("value", '-'), "value");
    }

    // ---- case conversion (in place) --------------------------------------

    TEST(StringUtilsTests, ToLower_InPlace_KnownVector)
    {
        std::string s = "MiXeD123!@#";
        str_to_lower(s);
        EXPECT_EQ(s, "mixed123!@#");
    }

    TEST(StringUtilsTests, ToUpper_InPlace_KnownVector)
    {
        std::string s = "MiXeD123!@#";
        str_to_upper(s);
        EXPECT_EQ(s, "MIXED123!@#");
    }

    TEST(StringUtilsTests, ToLowerToUpper_InPlace_EmptyString)
    {
        std::string s;
        str_to_lower(s);
        EXPECT_EQ(s, "");
        str_to_upper(s);
        EXPECT_EQ(s, "");
    }

    // ---- case conversion (copies) ----------------------------------------

    TEST(StringUtilsTests, ToLowerCopy_KnownVector_SourceUnchanged)
    {
        const std::string original = "MiXeD";
        EXPECT_EQ(str_to_lower_copy(original), "mixed");
        EXPECT_EQ(original, "MiXeD");
    }

    // REGRESSION GUARD (was a known defect, fixed in this PR):
    // str_to_upper_copy() used to transform an EMPTY string and return ""
    // for every input; it now copies the source first (mirroring
    // str_to_lower_copy).
    TEST(StringUtilsTests, ToUpperCopy_KnownVector_SourceUnchanged)
    {
        const std::string original = "MiXeD123";
        EXPECT_EQ(str_to_upper_copy(original), "MIXED123");
        EXPECT_EQ(original, "MiXeD123");
    }

    TEST(StringUtilsTests, ToUpperCopy_EmptyString_ReturnsEmpty)
    {
        EXPECT_EQ(str_to_upper_copy(""), "");
    }

    // ---- case-insensitive comparison --------------------------------------

    TEST(StringUtilsTests, IEquals_DifferingCase_True)
    {
        EXPECT_TRUE(str_iequals("hello", "HELLO"));
        EXPECT_TRUE(str_iequals("HeLLo", "hello"));
        EXPECT_TRUE(str_iequals("", ""));
        EXPECT_TRUE(str_iequals("abc123!@#", "ABC123!@#"));
    }

    TEST(StringUtilsTests, IEquals_DifferentContent_False)
    {
        EXPECT_FALSE(str_iequals("hello", "hell"));
        EXPECT_FALSE(str_iequals("hell", "hello"));
        EXPECT_FALSE(str_iequals("", "a"));
        EXPECT_FALSE(str_iequals("a", ""));
        EXPECT_FALSE(str_iequals("apple", "APPLE ")); // trailing space matters
    }

    TEST(StringUtilsTests, IEquals_HighBitBytes_CaseSensitiveInCLocale)
    {
        // Documented actual behavior: tolower() only folds ASCII under the C
        // locale, so Latin-1 letters do NOT compare case-insensitively.
        // (0xC9 = 'É', 0xE9 = 'é' as single CP1252 bytes.)
        EXPECT_FALSE(str_iequals(std::string(1, '\xC9'), std::string(1, '\xE9')));
        EXPECT_TRUE(str_iequals(std::string(1, '\xE9'), std::string(1, '\xE9')));
    }

    // ---- find_str_icmp -----------------------------------------------------

    TEST(StringUtilsTests, FindStrIcmp_FoundCaseInsensitive)
    {
        std::vector<std::string> values{ "Alpha", "beta", "GAMMA" };
        auto it = find_str_icmp(values.begin(), values.end(), "BETA");
        ASSERT_NE(it, values.end());
        EXPECT_EQ(*it, "beta");
        EXPECT_EQ(std::distance(values.begin(), it), 1);
    }

    TEST(StringUtilsTests, FindStrIcmp_NotFound_ReturnsEnd)
    {
        std::vector<std::string> values{ "Alpha", "beta" };
        EXPECT_EQ(find_str_icmp(values.begin(), values.end(), "delta"), values.end());
        EXPECT_EQ(find_str_icmp(values.begin(), values.end(), ""), values.end());
    }

    TEST(StringUtilsTests, FindStrIcmp_EmptyVector_ReturnsEnd)
    {
        std::vector<std::string> values;
        EXPECT_EQ(find_str_icmp(values.begin(), values.end(), "anything"), values.end());
    }

    TEST(StringUtilsTests, FindStrIcmp_ConstOverload_Found)
    {
        const std::vector<std::string> values{ "one", "TWO", "three" };
        auto it = find_str_icmp(values.cbegin(), values.cend(), "two");
        ASSERT_NE(it, values.cend());
        EXPECT_EQ(*it, "TWO");
    }

    // ---- path redaction for text that leaves the process ---------------

    TEST(StringUtilsTests, RedactPaths_BracketedPath_ReducedToItsLastComponent)
    {
        EXPECT_EQ(str_redact_paths("misc/info file does not exist: [/srv/designs/x/sample/misc/info]"),
            "misc/info file does not exist: [info]");
    }

    TEST(StringUtilsTests, RedactPaths_QuotedPath_ReducedToItsLastComponent)
    {
        EXPECT_EQ(str_redact_paths("cannot open \"/srv/designs/x/features\": denied"),
            "cannot open \"features\": denied");
    }

    TEST(StringUtilsTests, RedactPaths_BackslashSeparatedPath_ReducedOnEveryPlatform)
    {
        // judged by separators alone: no filesystem query, so the same result
        // whether or not the host treats a backslash as a separator
        EXPECT_EQ(str_redact_paths("cannot open [C:\\srv\\designs\\info]"), "cannot open [info]");
    }

    TEST(StringUtilsTests, RedactPaths_DirectoryWithTrailingSeparator_NamedByItsOwnName)
    {
        EXPECT_EQ(str_redact_paths("\"misc\" directory does not exist: [/srv/designs/x/sample/misc/]"),
            "\"misc\" directory does not exist: [misc]");
    }

    TEST(StringUtilsTests, RedactPaths_SeparatorOnlyToken_HasNoNameToHide)
    {
        EXPECT_EQ(str_redact_paths("root [/] and [//]"), "root [/] and [/]");
    }

    TEST(StringUtilsTests, RedactPaths_TokensWithoutSeparator_LeftAlone)
    {
        const std::string message = "design [m4v2_corrupt_design] token [$0 r10] record [L 0 0 1 1]";
        EXPECT_EQ(str_redact_paths(message), message);
    }

    TEST(StringUtilsTests, RedactPaths_SeparatorsOutsideTokens_LeftAlone)
    {
        // only a bracketed or quoted token is judged; free text is the
        // thrower's wording and may legitimately contain a slash
        const std::string message = "metric=1/2 imperial=0/1 units=MIL/100";
        EXPECT_EQ(str_redact_paths(message), message);
    }

    TEST(StringUtilsTests, RedactPaths_UnterminatedToken_RedactedThroughEndOfText)
    {
        // a token left open cannot be trusted to be path-free: everything
        // after the opener is treated as its content, and the token is closed
        EXPECT_EQ(str_redact_paths("cannot open [/srv/designs/x/info"), "cannot open [info]");
    }

    TEST(StringUtilsTests, RedactPaths_SeveralTokens_EachJudgedOnItsOwn)
    {
        EXPECT_EQ(str_redact_paths("a [/p/q/one] b [two] c \"three/four\" d"),
            "a [one] b [two] c \"four\" d");
    }

    TEST(StringUtilsTests, RedactPaths_EmptyTextAndEmptyTokens_LeftAlone)
    {
        EXPECT_EQ(str_redact_paths(""), "");
        EXPECT_EQ(str_redact_paths("[] \"\" a"), "[] \"\" a");
    }

    // ---- str_strip_path_roots / path_root_spellings -----------------------
    //
    // str_redact_paths reads brackets. A design's name is chosen by whoever
    // uploaded it, uploads accept ']' and '[', and the name is a directory of
    // the extracted path: "misc/info file does not exist:
    // [/srv/odb/designs/]x/sample_design/misc/info]" has its ']' inside the
    // path, and the bracket rule leaves "…/designs]x/sample_design/misc/info]"
    // — the designs directory's own name, and the rest of the path as free
    // text. The server's part of the path is therefore cut out first, by
    // knowing it. These tests pin that.

    TEST(StringUtilsTests, StripPathRoots_PathUnderTheRoot_CutBackToWhatFollowsIt)
    {
        EXPECT_EQ(str_strip_path_roots("cannot open [/srv/designs/x/misc/info]", {"/srv/designs"}),
            "cannot open [/x/misc/info]");
    }

    TEST(StringUtilsTests, StripPathRoots_EveryOccurrence_CutWhereverItStands)
    {
        // in brackets, in quotes, and bare at the end of the text
        EXPECT_EQ(str_strip_path_roots("a [/srv/designs/x] b \"/srv/designs/y/z\" c /srv/designs",
            {"/srv/designs"}),
            "a [/x] b \"/y/z\" c ");
        // and bare at the start of it
        EXPECT_EQ(str_strip_path_roots("/srv/designs/x: cannot open", {"/srv/designs"}), "/x: cannot open");
    }

    TEST(StringUtilsTests, StripPathRoots_LongerNameThatStartsWithTheRoot_LeftAlone)
    {
        // a root matches only where a path ends: these continue with a name
        EXPECT_EQ(str_strip_path_roots("[/srv/designs2/x] [/srv/designsx/y] (/srv/designs_a)",
            {"/srv/designs"}),
            "[/srv/designs2/x] [/srv/designsx/y] (/srv/designs_a)");
        // ... and so does one that goes on with a character outside ASCII.
        // Written as its UTF-8 bytes, so that every compiler encodes it alike.
        EXPECT_EQ(str_strip_path_roots("[/srv/designs\xC3\xA9/x]", {"/srv/designs"}), "[/srv/designs\xC3\xA9/x]");
    }

    TEST(StringUtilsTests, StripPathRoots_TheRootItself_CutHoweverItIsWritten)
    {
        const std::vector<std::string> roots{"/srv/designs"};
        // closed by a bracket or a quote ...
        EXPECT_EQ(str_strip_path_roots("cache directory [/srv/designs] and \"/srv/designs\"", roots),
            "cache directory [] and \"\"");
        // ... and bare: it is the server's directory outside brackets too,
        // wherever a path ends after it
        EXPECT_EQ(str_strip_path_roots("cache directory: /srv/designs", roots),
            "cache directory: ");
        EXPECT_EQ(str_strip_path_roots("cache directory: /srv/designs: not found", roots),
            "cache directory: : not found");
        // but the same letters with more of a name after them are another path
        EXPECT_EQ(str_strip_path_roots("cache directory: /srv/designs2", roots),
            "cache directory: /srv/designs2");
    }

    TEST(StringUtilsTests, StripPathRoots_RelativeRoot_MatchesOnlyAWholeComponent)
    {
        // the same word in the thrower's wording ("eda/data") is not a path
        // under the root: no separator follows it
        EXPECT_EQ(str_strip_path_roots("eda/data file does not exist: [data/x/misc/info]", {"data"}),
            "eda/data file does not exist: [/x/misc/info]");
    }

    TEST(StringUtilsTests, StripPathRoots_RootWrittenWithItsTrailingSeparator_CutWithIt)
    {
        // a directory typed with its trailing separator: the separator is
        // part of the root and goes with it
        EXPECT_EQ(str_strip_path_roots("cannot open [/srv/designs/sample/misc/info]", {"/srv/designs/"}),
            "cannot open [sample/misc/info]");
    }

    TEST(StringUtilsTests, StripPathRoots_SeveralRoots_EachCut)
    {
        EXPECT_EQ(str_strip_path_roots("a [/srv/designs/x] b \"/other/designs/y\"",
            {"/srv/designs", "/other/designs"}),
            "a [/x] b \"/y\"");
    }

    TEST(StringUtilsTests, StripPathRoots_RootsInAnyOrder_SameResult)
    {
        // one root written as the prefix of another: the longer is cut first,
        // whichever order the roots come in
        const std::string what = "cannot open [data/x] and [data/y]";
        EXPECT_EQ(str_strip_path_roots(what, {"data", "data/"}), "cannot open [x] and [y]");
        EXPECT_EQ(str_strip_path_roots(what, {"data/", "data"}), "cannot open [x] and [y]");

        // a designs directory given relative, and the same directory absolute:
        // the word alone must not be cut out of the absolute path
        const std::vector<std::string> longestFirst{"/home/user/data", "data"};
        const std::vector<std::string> shortestFirst{"data", "/home/user/data"};
        const std::string absolute = "misc/info file does not exist: [/home/user/data/]x/sample_design/misc/info]";
        const std::string relative = "misc/info file does not exist: [data/]x/sample_design/misc/info]";
        const std::string cut = "misc/info file does not exist: [/]x/sample_design/misc/info]";
        for (const auto* const roots : {&longestFirst, &shortestFirst})
        {
            EXPECT_EQ(str_strip_path_roots(absolute, *roots), cut);
            EXPECT_EQ(str_strip_path_roots(relative, *roots), cut);
        }
        EXPECT_EQ(str_redact_paths(cut), cut);
        EXPECT_EQ(cut.find("user"), std::string::npos);
    }

    TEST(StringUtilsTests, StripPathRoots_LettersBeforeTheRoot_ArePartOfAnotherName)
    {
        // the designs directory typed absolute, and typed relative ("designs")
        const std::vector<std::string> roots{"/srv/designs", "designs"};
        // a longer path that merely contains the root's letters
        EXPECT_EQ(str_strip_path_roots("[/x/srv/designs/y]", roots), "[/x/srv/designs/y]");
        // a word that merely ends with the root: a design's name or a token
        // from a design's file reaches the status text verbatim
        EXPECT_EQ(str_strip_path_roots("[xdesigns/y]", roots), "[xdesigns/y]");
        EXPECT_EQ(str_strip_path_roots("record [12 designs/4]", roots), "record [12 designs/4]");
        // the same letters as the start of another directory's name
        EXPECT_EQ(str_strip_path_roots("[/srv/designs-a/y] [/srv/designs.v2/y] [x_designs/y]", roots),
            "[/srv/designs-a/y] [/srv/designs.v2/y] [x_designs/y]");
        // a root right after a separator is a directory inside another path
        EXPECT_EQ(str_strip_path_roots("[x/./designs/y] [//srv/designs/z]", {"./designs", "/srv/designs"}),
            "[x/./designs/y] [//srv/designs/z]");
    }

    TEST(StringUtilsTests, StripPathRoots_OneNameRoot_CutOnlyWhereAPathGoesOn)
    {
        // The default designs directory is the relative "designs".
        const std::vector<std::string> roots{"designs"};
        // a path under it: in brackets, in quotes
        EXPECT_EQ(str_strip_path_roots("misc/info file does not exist: [designs/]x/sample_design/misc/info]", roots),
            "misc/info file does not exist: [/]x/sample_design/misc/info]");
        EXPECT_EQ(str_strip_path_roots("cannot open \"designs/x/info\": denied", roots),
            "cannot open \"/x/info\": denied");
        // not in free text: there the word is not told apart from a client's
        // own, and a relative one-word path shows nothing else of the server
        EXPECT_EQ(str_strip_path_roots("cannot open designs/x/info", roots), "cannot open designs/x/info");
        // not at the start of the text either. No message begins with a path,
        // and the first word of a diagnosis can be the directory's own name:
        // the path in brackets is cut, the word in front of it is not
        EXPECT_EQ(str_strip_path_roots("designs/]x/sample_design/misc/info", roots),
            "designs/]x/sample_design/misc/info");
        EXPECT_EQ(str_strip_path_roots("misc/info file does not exist: [misc/]x/sample_design/misc/info]", {"misc"}),
            "misc/info file does not exist: [/]x/sample_design/misc/info]");
        // the same when the one name is typed with its trailing separator: it
        // goes with the root
        EXPECT_EQ(str_strip_path_roots("cannot open [data/x/info]", {"data/"}), "cannot open [x/info]");
        EXPECT_EQ(str_strip_path_roots("cannot open \"data/x/info\": denied", {"data/"}),
            "cannot open \"x/info\": denied");
        EXPECT_EQ(str_strip_path_roots("cannot open data/x/info", {"data/"}), "cannot open data/x/info");
        EXPECT_EQ(str_strip_path_roots("record [12 data/4]", {"data/"}), "record [12 data/4]");
        // The same word with a closer or nothing after it is left alone: a
        // design is named in a status verbatim, and it may be called "designs".
        const std::string named = "Failed to load design \"designs\": could not extract or parse archive";
        EXPECT_EQ(str_strip_path_roots(named, roots), named);
        // Nor may a one-word root eat the thrower's own wording or the last
        // component of a diagnosis
        const std::string fixed = "Failed to load design \"zzt\": could not extract or parse archive";
        EXPECT_EQ(str_strip_path_roots(fixed, {"archive"}), fixed);
        EXPECT_EQ(str_strip_path_roots("misc/info file does not exist: [info]", {"info"}),
            "misc/info file does not exist: [info]");
        // an absolute root is the server's whatever follows it
        EXPECT_EQ(str_strip_path_roots("cache directory [/srv/designs]", {"/srv/designs"}),
            "cache directory []");
    }

    TEST(StringUtilsTests, StripPathRoots_RootAfterPunctuation_CutToo)
    {
        // what precedes a path in a message is whatever the thrower wrote
        EXPECT_EQ(str_strip_path_roots("path=/srv/designs/x (in /srv/designs)", {"/srv/designs"}),
            "path=/x (in )");
    }

    TEST(StringUtilsTests, StripPathRoots_NoRootsOrEmptyRootOrEmptyText_TextLeftAsItIs)
    {
        const std::string message = "cannot open [/srv/designs/x]";
        EXPECT_EQ(str_strip_path_roots(message, {}), message);
        EXPECT_EQ(str_strip_path_roots(message, {""}), message);
        EXPECT_EQ(str_strip_path_roots("", {"/srv/designs"}), "");
    }

    TEST(StringUtilsTests, StripPathRoots_NameInsideThePathCannotHideTheRoot)
    {
        const std::vector<std::string> roots{"/srv/odb/designs"};
        const std::string lead = "misc/info file does not exist: [/srv/odb/designs/";
        const std::string tail = "/sample_design/misc/info]";
        // a leading ']', a ']' after a name, and both brackets in the name
        EXPECT_EQ(str_strip_path_roots(lead + "]x" + tail, roots),
            "misc/info file does not exist: [/]x" + tail);
        EXPECT_EQ(str_strip_path_roots(lead + "a]b" + tail, roots),
            "misc/info file does not exist: [/a]b" + tail);
        EXPECT_EQ(str_strip_path_roots(lead + "]b[c" + tail, roots),
            "misc/info file does not exist: [/]b[c" + tail);
    }

    TEST(StringUtilsTests, StripPathRoots_ThenRedactPaths_BracketInTheNameLeaksNoServerDirectory)
    {
        // the two steps as the status formatter applies them
        const std::vector<std::string> roots{"/srv/odb/designs"};
        const std::string what = "misc/info file does not exist: [/srv/odb/designs/]x/sample_design/misc/info]";
        const auto status = str_redact_paths(str_strip_path_roots(what, roots));

        // the bracket rule still cuts at the ']' of the name: what it leaves
        // as free text is the design's own name and the archive's contents
        EXPECT_EQ(status, "misc/info file does not exist: [/]x/sample_design/misc/info]");
        EXPECT_EQ(status.find("designs"), std::string::npos);
        EXPECT_EQ(status.find("/srv"), std::string::npos);
    }

    TEST(StringUtilsTests, StripPathRoots_ThenRedactPaths_NameWithoutABracket_SameResultAsBefore)
    {
        const std::vector<std::string> roots{"/srv/odb/designs"};
        const std::string what = "misc/info file does not exist: [/srv/odb/designs/plain/sample_design/misc/info]";
        EXPECT_EQ(str_redact_paths(str_strip_path_roots(what, roots)),
            "misc/info file does not exist: [info]");
    }

    // A limit, pinned. The one-name rule reads characters, not where they
    // come from. A design named `]""designs` puts a quote and the
    // directory's own word right after its `]`, which is what a quoted
    // relative path looks like there: the word is cut, and the design is
    // reported without it. Nothing of the server's is left.
    TEST(StringUtilsTests, StripPathRoots_ThenRedactPaths_NameEndingInAQuoteAndTheDirectorysWord_TheWordIsCutToo)
    {
        const std::vector<std::string> roots{"/home/user/designs", "designs"};
        const std::string what = "features file does not exist: [/home/user/designs/]\"\"designs/misc/info]";
        EXPECT_EQ(str_redact_paths(str_strip_path_roots(what, roots)),
            "features file does not exist: [/]\"\"/misc/info]");
    }

    TEST(StringUtilsTests, PathRootSpellings_AbsoluteDirectory_GivenAndResolvedSpellings)
    {
        auto temp = TestUtils::createManagedTempDirectory("odbtest_roots");
        ASSERT_NE(temp, nullptr);
        const auto given = temp->path().lexically_normal().string();

        const auto spellings = path_root_spellings(given);

        // as given; with symbolic links resolved, when the path has any
        // (macOS: /var -> /private/var)
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), given), spellings.end());
        EXPECT_NE(std::find(spellings.begin(), spellings.end(),
            std::filesystem::weakly_canonical(given).lexically_normal().string()), spellings.end());
    }

    TEST(StringUtilsTests, PathRootSpellings_RelativeDirectory_TypedNormalizedAndAbsoluteSpellings)
    {
        namespace fs = std::filesystem;
        // nothing of it needs to exist
        const auto normalized = fs::path("zzt_no_such_dir/designs").lexically_normal().string();
        const auto absolute = fs::absolute(fs::path(normalized)).lexically_normal().string();

        const auto spellings = path_root_spellings("zzt_no_such_dir/designs");

        // as typed; normalized (the platform's own separator); absolute
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), "zzt_no_such_dir/designs"),
            spellings.end());
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), normalized), spellings.end());
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), absolute), spellings.end());
    }

    TEST(StringUtilsTests, PathRootSpellings_TextThatIsNotNormal_IsASpellingToo)
    {
        namespace fs = std::filesystem;
        // a path is built from the text as typed whenever nothing normalizes
        // it in between
        const auto typed = "/srv/./designs";
        const auto spellings = path_root_spellings(typed);

        EXPECT_NE(std::find(spellings.begin(), spellings.end(), typed), spellings.end());
        EXPECT_NE(std::find(spellings.begin(), spellings.end(),
            fs::path(typed).lexically_normal().string()), spellings.end());
    }

    TEST(StringUtilsTests, PathRootSpellings_DirectoryTypedWithATrailingSeparator_StillCuts)
    {
        // lexically_normal keeps a trailing separator; the cut cannot depend
        // on its absence
        const auto spellings = path_root_spellings("/srv/designs/");
        ASSERT_FALSE(spellings.empty());
        // a spelling that carries the separator is tried before one without
        // it, so the separator goes with it
        EXPECT_EQ(str_strip_path_roots("cannot open [/srv/designs/]x/misc/info]", spellings),
            "cannot open []x/misc/info]");
        // ... and the typed text is listed once more without its separator
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), "/srv/designs"), spellings.end());

        // a typed text that is not in normal form is cut with its separator
        // too, so that none of it is left over
        EXPECT_EQ(str_strip_path_roots("cannot open [/srv/./designs/]x/misc/info]", path_root_spellings("/srv/./designs/")),
            "cannot open []x/misc/info]");
    }

    // A path is joined onto the directory with the platform's own separator
    // (std::filesystem::path::operator/), and parent_path() drops a typed
    // trailing separator first: "C:/designs/" typed comes back as
    // "C:/designs\name" on Windows. Neither the typed text nor its normal form
    // occurs in that, only the typed text without its separator. Both
    // separators are judged alike here, so the expectation is the same on
    // every platform.
    TEST(StringUtilsTests, PathRootSpellings_DirectoryTypedWithForwardSlashes_PathJoinedWithBackslashesStillCuts)
    {
        const auto spellings = path_root_spellings("C:/designs/");
        EXPECT_EQ(str_redact_paths(str_strip_path_roots("cannot open [C:/designs\\]x/misc/info]", spellings)),
            "cannot open [/]x/misc/info]");

        // every separator at the end goes, not only the first
        const auto doubled = path_root_spellings("C:/designs//");
        EXPECT_NE(std::find(doubled.begin(), doubled.end(), "C:/designs"), doubled.end());
    }

    // The form a server is started in from a container's working directory
    // ("--designs-dir ./designs"): as typed, and as std::filesystem
    // normalizes it, without the dot.
    TEST(StringUtilsTests, PathRootSpellings_RelativeDirectoryTypedWithADot_ListedWithoutIt)
    {
        const auto spellings = path_root_spellings("./designs");
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), "./designs"), spellings.end());
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), "designs"), spellings.end());
    }

    TEST(StringUtilsTests, PathRootSpellings_TextOfSeparatorsOnly_NoEmptySpelling)
    {
        // "/" is a file-system root and names no directory of its own, so it
        // is not listed. "\\" is one too on Windows and an ordinary name on
        // the other platforms, which list it; without its trailing separator
        // it is empty, and that is no spelling.
        for (const auto* const typed : { "/", "//", "\\\\" })
        {
            const auto spellings = path_root_spellings(typed);
            EXPECT_EQ(std::find(spellings.begin(), spellings.end(), ""), spellings.end()) << typed;
        }
    }

    TEST(StringUtilsTests, PathRootSpellings_ThroughASymbolicLink_LinkAndTargetSpellings)
    {
        auto temp = TestUtils::createManagedTempDirectory("odbtest_roots");
        ASSERT_NE(temp, nullptr);
        const auto target = temp->path() / "target";
        const auto link = temp->path() / "link";
        std::error_code ec;
        std::filesystem::create_directory(target, ec);
        ASSERT_FALSE(ec) << ec.message();
        // a link to a directory. One made for a file was accepted by the
        // Windows runner, which then refused to resolve it, so nothing was
        // asserted there
        std::filesystem::create_directory_symlink(target, link, ec);
        if (ec)
        {
            GTEST_SKIP() << "a symbolic link cannot be created here: " << ec.message();
        }
        const auto resolved = std::filesystem::weakly_canonical(link, ec);
        if (ec)
        {
            // a runner may accept the link and then refuse to resolve it
            // ("Access is denied")
            GTEST_SKIP() << "a symbolic link cannot be resolved here: " << ec.message();
        }
        const auto linkSpelling = link.lexically_normal().string();
        const auto targetSpelling = resolved.lexically_normal().string();
        ASSERT_NE(linkSpelling, targetSpelling) << "the temporary directory's own path has a symbolic link";

        const auto spellings = path_root_spellings(linkSpelling);

        // a path written through the link and one written through the target
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), linkSpelling), spellings.end());
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), targetSpelling), spellings.end());
    }

    namespace
    {
        // Puts the process back into its working directory, whatever leaves
        // the scope
        struct RestoreCurrentPath
        {
            std::filesystem::path saved = std::filesystem::current_path();

            ~RestoreCurrentPath()
            {
                std::error_code ec;
                std::filesystem::current_path(saved, ec);
            }
        };
    }

    // A relative directory: made absolute is a spelling of its own, beside
    // the one with links resolved, also where the two differ.
    TEST(StringUtilsTests, PathRootSpellings_RelativeDirectoryThroughASymbolicLink_AbsoluteAndResolvedSpellings)
    {
        namespace fs = std::filesystem;
        auto temp = TestUtils::createManagedTempDirectory("odbtest_roots");
        ASSERT_NE(temp, nullptr);
        const auto target = temp->path() / "target";
        std::error_code ec;
        fs::create_directory(target, ec);
        ASSERT_FALSE(ec) << ec.message();
        fs::create_directory_symlink(target, temp->path() / "link", ec);
        if (ec)
        {
            GTEST_SKIP() << "a symbolic link cannot be created here: " << ec.message();
        }
        // the directory is relative, so the process stands next to the link
        RestoreCurrentPath restore;
        fs::current_path(temp->path(), ec);
        ASSERT_FALSE(ec) << ec.message();
        const auto resolved = fs::weakly_canonical("link", ec);
        if (ec)
        {
            // a runner may accept the link and then refuse to resolve it
            // ("Access is denied")
            GTEST_SKIP() << "a symbolic link cannot be resolved here: " << ec.message();
        }
        const auto absoluteSpelling = fs::absolute("link").lexically_normal().string();
        const auto targetSpelling = resolved.lexically_normal().string();
        ASSERT_NE(absoluteSpelling, targetSpelling) << "the temporary directory's own path has a symbolic link";

        const auto spellings = path_root_spellings("link");

        EXPECT_NE(std::find(spellings.begin(), spellings.end(), absoluteSpelling), spellings.end());
        EXPECT_NE(std::find(spellings.begin(), spellings.end(), targetSpelling), spellings.end());
    }

    TEST(StringUtilsTests, PathRootSpellings_FormWithoutADirectoryOfItsOwn_LeftOut)
    {
        // removing "" or "/" would edit text that is not the server's
        EXPECT_TRUE(path_root_spellings("").empty());
        EXPECT_TRUE(path_root_spellings("/").empty());
#ifdef _WIN32
        EXPECT_TRUE(path_root_spellings("C:\\").empty());
#endif
        // "." names one, but only through the working directory
        for (const auto& spelling : path_root_spellings("."))
        {
            EXPECT_NE(spelling, ".");
            EXPECT_NE(spelling, "/");
            EXPECT_FALSE(spelling.empty());
        }
    }

    TEST(StringUtilsTests, PathRootSpellings_NoSpellingTwice)
    {
        auto temp = TestUtils::createManagedTempDirectory("odbtest_roots");
        ASSERT_NE(temp, nullptr);
        const auto spellings = path_root_spellings(temp->path().string());
        ASSERT_FALSE(spellings.empty());
        auto sorted = spellings;
        std::sort(sorted.begin(), sorted.end());
        EXPECT_EQ(std::unique(sorted.begin(), sorted.end()), sorted.end());
    }
} // namespace Odb::Test

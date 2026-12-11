#include "str_utils.h"
#include <iostream>
#include <string>
#include <algorithm>
#include <vector>
#include <filesystem>
#include <system_error>


namespace Utils
{

    static bool case_insensitive_compare(const std::string& s1, const std::string& s2);

    namespace
    {
        bool is_path_separator(char c)
        {
            return c == '/' || c == '\\';
        }

        // The last component of `path` judged by separators alone, with no
        // filesystem query, so the result is the same on every platform:
        // "/srv/designs/x/misc/info" -> "info", "/srv/designs/x/misc/" -> "misc",
        // "C:\\srv\\info" -> "info". A separator-only path has no name; "/" is
        // returned for it.
        std::string last_path_component(const std::string& path)
        {
            std::size_t end = path.size();
            while (end > 1 && is_path_separator(path[end - 1]))
            {
                --end;
            }
            const auto last_separator = path.find_last_of("/\\", end - 1);
            if (last_separator == std::string::npos)
            {
                return path.substr(0, end);
            }
            return last_separator + 1 == end ? "/" : path.substr(last_separator + 1, end - last_separator - 1);
        }
    }

    std::string str_redact_paths(const std::string& message)
    {
        std::string redacted;
        redacted.reserve(message.size());
        std::size_t pos = 0;
        while (pos < message.size())
        {
            const char opener = message[pos];
            if (opener != '[' && opener != '"')
            {
                redacted.push_back(opener);
                ++pos;
                continue;
            }

            const char closer = opener == '[' ? ']' : '"';
            const auto close = message.find(closer, pos + 1);
            // An unterminated token runs to the end of the text
            const auto content_end = close == std::string::npos ? message.size() : close;
            const auto content = message.substr(pos + 1, content_end - pos - 1);

            redacted.push_back(opener);
            redacted += content.find_first_of("/\\") == std::string::npos
                ? content
                : last_path_component(content);
            redacted.push_back(closer);

            if (close == std::string::npos)
            {
                break;
            }
            pos = close + 1;
        }
        return redacted;
    }

    std::vector<std::string> path_root_spellings(const std::string& directory)
    {
        namespace fs = std::filesystem;
        std::vector<std::string> spellings;
        // Nothing is built from an empty path. Left to the standard library,
        // "absolute" of one can be the working directory (libc++).
        if (directory.empty())
        {
            return spellings;
        }
        const auto add = [&spellings](const std::string& text)
        {
            if (!text.empty() && std::find(spellings.begin(), spellings.end(), text) == spellings.end())
            {
                spellings.push_back(text);
            }
        };
        // `text` without the separators at its end ("C:/designs/" is
        // "C:/designs"; "/" is empty)
        const auto withoutTrailingSeparators = [](const std::string& text)
        {
            auto end = text.size();
            while (end > 0 && is_path_separator(text[end - 1]))
            {
                --end;
            }
            return text.substr(0, end);
        };
        // Nothing to remove for a form that is not a directory of its own:
        // removing "." or "/" would edit text that is not the server's
        const auto isADirectoryOfItsOwn = [](const fs::path& form)
        {
            return !form.empty() && form != "." && form.has_relative_path();
        };

        const fs::path given(directory);
        const auto normalized = given.lexically_normal();
        if (isADirectoryOfItsOwn(normalized))
        {
            // The text as typed is what a path is built from whenever nothing
            // normalizes it in between: the listing of the designs directory,
            // and the archive extractor's fallback
            add(directory);
            // ... and once more without a separator at its end: a path is
            // joined onto the directory with the platform's own separator,
            // and parent_path() drops the typed one first, so "C:/designs/"
            // typed comes back as "C:/designs\name" on Windows, which the
            // typed text itself does not match
            add(withoutTrailingSeparators(directory));
            // Normalized: the platform's own separators, no "." and no doubled
            // separator. A trailing separator stays ("/srv/designs/" is
            // already normal); a root written with one ends at a component
            // boundary by itself for str_strip_path_roots.
            add(normalized.string());
        }
        std::error_code ec;
        const auto absolute = fs::absolute(given, ec).lexically_normal();
        if (!ec && isADirectoryOfItsOwn(absolute))
        {
            add(absolute.string());
        }
        ec.clear();
        const auto resolved = fs::weakly_canonical(given, ec).lexically_normal();
        if (!ec && isADirectoryOfItsOwn(resolved))
        {
            add(resolved.string());
        }
        return spellings;
    }

    std::string str_strip_path_roots(const std::string& message, const std::vector<std::string>& roots)
    {
        // The longest root first: spellings of one directory can begin with
        // one another ("designs/" as typed and "designs" without its
        // separator), and cutting the shorter one out first would take the
        // beginning of the match away from the longer one, leaving the longer
        // one's separator in the text
        auto ordered = roots;
        std::stable_sort(ordered.begin(), ordered.end(),
            [](const std::string& a, const std::string& b) { return a.size() > b.size(); });

        // True for a character that cannot be part of a path name: a
        // separator, a bracket, a quote, whitespace, punctuation. Letters,
        // digits, "_", ".", "-" and the bytes of a multi-byte character can.
        const auto endsAName = [](char c)
        {
            const auto uc = static_cast<unsigned char>(c);
            const bool letter = (uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z');
            const bool digit = uc >= '0' && uc <= '9';
            return uc < 0x80 && !letter && !digit && c != '_' && c != '.' && c != '-';
        };
        // True when a path may begin at `pos`: at the start of the text, or
        // after a character that cannot be part of a path name and is not a
        // separator. After a separator comes a component of a path that is
        // already under way, so the root is a directory inside another one.
        const auto beginsAPath = [&endsAName](const std::string& text, std::size_t pos)
        {
            if (pos == 0)
            {
                return true;
            }
            const char before = text[pos - 1];
            return !is_path_separator(before) && endsAName(before);
        };

        std::string stripped = message;
        for (const auto& root : ordered)
        {
            if (root.empty())
            {
                continue;
            }
            // A root written with its trailing separator ends at a component
            // boundary by itself
            const bool endsAtComponent = is_path_separator(root.back());
            // A root that is one name ("designs", the default directory) is
            // cut only where a path is written: inside brackets or quotes, and
            // with a path going on after it. Elsewhere that word may be a
            // client's own — a design is named in a status verbatim, and it
            // may itself be called "designs" — or the thrower's: no message
            // begins with a path, and the first word of a diagnosis can be
            // anything, the directory's own name included.
            auto names = root;
            while (names.size() > 1 && is_path_separator(names.back()))
            {
                names.pop_back();
            }
            const bool isOneName = names.find_first_of("/\\") == std::string::npos;
            std::size_t pos = 0;
            while ((pos = stripped.find(root, pos)) != std::string::npos)
            {
                const auto after = pos + root.size();
                const bool beginsHere = isOneName
                    ? (pos > 0 && (stripped[pos - 1] == '[' || stripped[pos - 1] == '"'))
                    : beginsAPath(stripped, pos);
                // A path goes on after the root where a separator follows it,
                // or where the root ends in one (it was typed with it)
                const bool pathGoesOn = endsAtComponent
                    || (after < stripped.size() && is_path_separator(stripped[after]));
                const bool endsHere = endsAtComponent || after == stripped.size()
                    || endsAName(stripped[after]);
                if (!beginsHere || !endsHere || (isOneName && !pathGoesOn))
                {
                    pos = after;
                    continue;
                }
                stripped.erase(pos, root.size());
            }
        }
        return stripped;
    }

    //! std::isspace(char) can only handle chars in the range [0,255] 
    //! so we need to cast the it's argument to unsigned char
    // trim from start (in place)
    std::string& str_ltrim(std::string& s)
    {
        auto it = std::find_if(s.begin(), s.end(),
            [](unsigned char c) {
                return !std::isspace(c);
            });
        s.erase(s.begin(), it);
        return s;
    }

    // trim from end (in place)
    std::string& str_rtrim(std::string& s)
    {
        auto it = std::find_if(s.rbegin(), s.rend(),
            [](unsigned char c) {
                return !std::isspace(c);
            });
        s.erase(it.base(), s.end());
        return s;
    }

    // trim from both ends (in place)
    std::string& str_trim(std::string& s)
    {
        return str_ltrim(str_rtrim(s));
    }

    std::string& str_ltrim(std::string& s, /*unsigned*/ char toRemove)
    {
        auto it = std::find_if(s.begin(), s.end(),
            [toRemove](/*unsigned*/ char c) {
                return c != toRemove;
            });
        s.erase(s.begin(), it);
        return s;
    }

    // trim from end (in place)
    std::string& str_rtrim(std::string& s, /*unsigned*/ char toRemove)
    {
        auto it = std::find_if(s.rbegin(), s.rend(),
            [toRemove](/*unsigned*/ char c) {
                return c != toRemove;
            });
        s.erase(it.base(), s.end());
        return s;
    }

    // trim from both ends (in place)
    std::string& str_trim(std::string& s, /*unsigned*/ char toRemove)
    {
        return str_ltrim(str_rtrim(s, toRemove), toRemove);
    }

    // trim from start (copying)
    std::string str_ltrim_copy(const std::string& s)
    {
        auto copy(s);
        return str_ltrim(copy);
    }

    // trim from end (copying)
    std::string str_rtrim_copy(const std::string& s)
    {
        auto copy(s);
        return str_rtrim(copy);
    }

    // trim from both ends (copying)
    std::string str_trim_copy(const std::string& s)
    {
        auto copy(s);
        return str_trim(copy);
    }

    std::string str_ltrim_copy(const std::string& s, /*unsigned*/ char toRemove)
    {
        auto copy(s);
        return str_ltrim(copy, toRemove);
    }

    // trim from end (copying)
    std::string str_rtrim_copy(const std::string& s, /*unsigned*/ char toRemove)
    {
        auto copy(s);
        return str_rtrim(copy, toRemove);
    }

    // trim from both ends (copying)
    std::string str_trim_copy(const std::string& s, /*unsigned*/ char toRemove)
    {
        auto copy(s);
        return str_trim(copy, toRemove);
    }

    void str_to_lower(std::string& s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    }

    void str_to_upper(std::string& s)
    {
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
	}   

    std::string str_to_lower_copy(const std::string& s)
    {
        std::string copy = s;
        std::transform(copy.begin(), copy.end(), copy.begin(), [](unsigned char c) { return std::tolower(c); });
        return copy;
    }

    std::string str_to_upper_copy(const std::string& s)
    {
        std::string copy = s;
        std::transform(copy.begin(), copy.end(), copy.begin(), [](unsigned char c) { return std::toupper(c); });
        return copy;
    }

    bool str_iequals(const std::string& s1, const std::string& s2)
    {
        return case_insensitive_compare(s1, s2);
    }

    std::vector<std::string>::iterator find_str_icmp(std::vector<std::string>::iterator first, std::vector<std::string>::iterator last, const std::string& val)
    {
        return std::find_if(first, last, [&val](const std::string& s) { return case_insensitive_compare(s, val); });
    }

    std::vector<std::string>::const_iterator find_str_icmp(const std::vector<std::string>::const_iterator first, const std::vector<std::string>::const_iterator last, const std::string& val)
    {
        return std::find_if(first, last, [&val](const std::string& s) { return case_insensitive_compare(s, val); });
    }

    static bool case_insensitive_compare(const std::string& s1, const std::string& s2)
    {
        return std::equal(
            s1.begin(), s1.end(),
            s2.begin(), s2.end(),
            [](char c1, char c2)
            {
                return std::tolower(c1) == std::tolower(c2);
            });
    }

  //  UTILS_EXPORT std::string Utils::str_replace(const std::string& s, const std::string& from, const std::string& to)
  //  {
  //      std::string result;
		//result.reserve(s.length()); // avoids a few memory allocations

		//std::string::size_type lastPos = 0;
		//std::string::size_type findPos;

  //      while (std::string::npos != (findPos = s.find(from, lastPos)))
  //      {
		//	result.append(s, lastPos, findPos - lastPos);
		//	result += to;
		//	lastPos = findPos + from.length();
		//}

		//// Care for the rest after last occurrence
		//result += s.substr(lastPos);

		//return result;
  //  }
}

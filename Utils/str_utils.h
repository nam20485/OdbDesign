#pragma once

#include <string>
#include "utils_export.h"
#include <vector>


namespace Utils
{
	// trim from start (in place)
	UTILS_EXPORT std::string& str_ltrim(std::string& s);
	// trim from end (in place)
	UTILS_EXPORT std::string& str_rtrim(std::string& s);
	// trim from both ends (in place)
	UTILS_EXPORT std::string& str_trim(std::string& s);

	UTILS_EXPORT std::string& str_ltrim(std::string& s, /*unsigned*/ char toRemove);
	// trim from end (in place)
	UTILS_EXPORT std::string& str_rtrim(std::string& s, /*unsigned*/ char toRemove);
	// trim from both ends (in place)
	UTILS_EXPORT std::string& str_trim(std::string& s, /*unsigned*/ char toRemove);

	// trim from start (copying)
	UTILS_EXPORT std::string str_ltrim_copy(const std::string& s);
	// trim from end (copying)
	UTILS_EXPORT std::string str_rtrim_copy(const std::string& s);
	// trim from both ends (copying)
	UTILS_EXPORT std::string str_trim_copy(const std::string& s);

	UTILS_EXPORT std::string str_ltrim_copy(const std::string&, /*unsigned*/ char toRemove);
	// trim from end (copying)
	UTILS_EXPORT std::string str_rtrim_copy(const std::string&, /*unsigned*/ char toRemove);
	// trim from both ends (copying)
	UTILS_EXPORT std::string str_trim_copy(const std::string&, /*unsigned*/ char toRemove);

	UTILS_EXPORT void str_to_lower(std::string& s);
	UTILS_EXPORT void str_to_upper(std::string& s);

	UTILS_EXPORT std::string str_to_lower_copy(const std::string& s);
	UTILS_EXPORT std::string str_to_upper_copy(const std::string& s);

	// Returns `message` with every bracketed ([...]) or double-quoted ("...")
	// token that contains a path separator reduced to its last path component:
	// "cannot open [/srv/designs/x/misc/info]" becomes "cannot open [info]".
	// Tokens without a separator are returned as they are. For text that
	// leaves the process (API error statuses): a path is the server's layout,
	// which the client has no need for.
	// Two limits of that guarantee:
	// - Only bracketed or quoted tokens are examined, so a path written in
	//   free text ("cannot open /srv/x/info") passes through unchanged. Every
	//   message that can leave the process must put a path in brackets or
	//   quotes.
	// - A token ends at its first closer. A path holding text a client chose
	//   can contain one: a design's name is a directory of its extracted
	//   path, and uploads accept '[' and ']'. A ']' in the name ends the
	//   token early and leaves the rest of the path as free text. Where that
	//   can happen, cut the server's part of the path out first, by knowing
	//   it: path_root_spellings and str_strip_path_roots.
	UTILS_EXPORT std::string str_redact_paths(const std::string& message);

	// Every spelling in which `directory` can appear at the start of a path
	// this process builds from it: as typed, normalized, made absolute, and
	// with symbolic links resolved. The typed text is listed with a trailing
	// separator and, when it has one, once more without it: a path is joined
	// onto the directory with the platform's own separator. Duplicates are
	// left out, and so is a form that names no directory of its own (empty,
	// ".", a file-system root).
	UTILS_EXPORT std::vector<std::string> path_root_spellings(const std::string& directory);

	// Returns `message` with every occurrence of a path that lies in one of
	// `roots` cut back to what follows the root: "cannot open
	// [/srv/designs/x/misc/info]" becomes "cannot open [/x/misc/info]" for the
	// root "/srv/designs". A root matches only where a path begins and ends.
	// A path begins at the start of the text or after a character that
	// cannot be part of a path name and is not a separator (a bracket, a
	// quote, whitespace, punctuation); it ends at a separator, at such a
	// character, or at the end of the text. So "/srv/designs2/x" and
	// "xdesigns" are not touched, and a root right after a separator is a
	// directory inside another path, not its beginning.
	// A root that is one name ("designs") is cut only inside brackets or
	// quotes and only where a path goes on after it: elsewhere that word
	// may be a client's own or the thrower's — a design is named in a
	// status verbatim, and may itself be called "designs". The rule reads
	// characters, not where they come from, so it cannot tell the word from
	// the start of a path where a client's text puts one: a design named
	// `]""designs` is reported without the word ("[/]""/misc/info]").
	// Unlike str_redact_paths this needs no brackets to find the server's
	// part of a path, so text chosen by a client cannot hide it. The roots
	// are cut out one after the other, the longest first, each from the
	// text as the earlier ones have left it.
	UTILS_EXPORT std::string str_strip_path_roots(const std::string& message, const std::vector<std::string>& roots);

	//UTILS_EXPORT std::string str_replace(const std::string& s, const std::string& from, const std::string& to);	

	UTILS_EXPORT bool str_iequals(const std::string& s1, const std::string& s2);	

	UTILS_EXPORT std::vector<std::string>::iterator find_str_icmp(std::vector<std::string>::iterator first, 
																  std::vector<std::string>::iterator last, 
																  const std::string& val);

	UTILS_EXPORT std::vector<std::string>::const_iterator find_str_icmp(const std::vector<std::string>::const_iterator first,
																		const std::vector<std::string>::const_iterator last,
																		const std::string& val);

}
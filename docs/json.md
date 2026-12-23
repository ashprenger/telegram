> **Component documentation.** Files to take: `include/ashprenger/json.hpp`, the folder `include/ashprenger/json/` (`json.hpp`, `value.hpp`,
> `object.hpp`, `errors.hpp`, `sax.hpp`) **and** `containers/unordered_map.hpp`. Dependencies: the standard library only (C++20); `std::format`
> support is used when `<format>` exists. Namespace: `ashprenger::json`. CMake: link `ashprenger::json`, or add the
> include folder. Index: [system.md](system.md).


# JSON (`ashprenger::json`)

```cpp
#include <ashprenger/json.hpp>
using namespace ashprenger;

json::object o = json::parse(R"({"name": "anna", "tags": ["a", "b"], "n": 5, "a": {"b": [1, 2]}})");
std::string name = o.at("name").as_string();
for (const auto& tag : o.at("tags")) std::cout << tag.as_string() << '\n';
int n = o.get<int>("n", 0);                       // 0 if there is no "n" or it is null
int second = o.at_path("a.b[1]").as_int();
std::vector<std::string> tags = o.at("tags").as<std::vector<std::string>>();   // a container back
o.set("ok", true).set("ports", std::vector<int>{993, 143});                    // chaining
std::cout << o.dump(2);                           // pretty printed, indent 2, keys sorted
```

## Types

| Class | Description |
|---|---|
| `json::object` | `unordered_map<std::string, value>` with `get`, `try_get`, `find_value`, `at_path`, `find_path`, `set_path`, `set`, `==`. The hash is transparent (`string_hash`), so a lookup by `string_view` builds no `std::string`. The order the keys were added in is kept (`key_list()`, `key_order::insertion`). |
| `json::value` | One JSON value. Holding an array it works as a container; holding an object it gives its members by key. |
| `json::array` | `std::vector<value>`. |

`value::value_t`: `t_null, t_boolean, t_number (int64), t_u_number (uint64), t_floating, t_number_text, t_string,
t_array, t_object`. The parser reads non-negative integers as `t_u_number`, negative ones as `t_number`, numbers with a
fraction or exponent as `t_floating`. An integer that does not fit into 64 bits normally becomes a double; with
`parse_options::keep_number_text = true` it is kept as `t_number_text` and `number_text()` returns its original text
(no precision loss, JSON/raw-number style; `is_number_text()` tells it apart). Without the option the old double
conversion stays for compatibility. `raw_number` can also be put into a `value` directly and prints verbatim (the
text is not validated, so it must already be valid JSON number text). For a document that is too large for the
DOM (or whose tree must not be built at all) use the streaming SAX parser below (J14): it reads the stream in chunks
and reports every value with its exact number text, so an integer bigger than 64 bits loses no precision there either.

## Construction

| Argument | Value |
|---|---|
| nothing, `nullptr` | `null` |
| `bool` | boolean |
| any integer type | signed: `t_number`, unsigned: `t_u_number` (`value(5)` is not ambiguous) |
| `double`, `float` | floating |
| `std::string`, `std::string_view`, `const char*` | string (`value("text")` is a string, not a bool) |
| `array`, `object` | array, object |
| `{a, b, c}` | an **array** of the values (a brace list is never an object, see `obj()`) |

Containers are converted by the constructors, so they can be given wherever a value is expected (`o["k"] = ...`,
`insert_or_assign`, `push_back`):

| Container | Value |
|---|---|
| `std::vector`, `std::list`, `std::deque`, `std::set`, `std::array`, a C array, any range | an **array**; the elements are converted as values (`std::vector<std::vector<int>>` is an array of arrays) |
| `std::map`, `std::unordered_map`, any container with `key_type` / `mapped_type` | an **object**; keys that are texts are the names, integer keys are written in decimal (`{"7": ...}`) |

```cpp
json::value tags = std::vector<std::string>{"a", "b"};              // ["a","b"]
json::object o(std::map<std::string, int>{{"x", 1}});               // {"x":1}
o["ports"] = std::set<int>{993, 143};                               // "ports": [143,993]
o["limits"] = std::unordered_map<std::string, double>{{"cpu", 0.5}};  // "limits": {"cpu":0.5}
```

A temporary container is moved from. Texts (`std::string`, `string_view`, `const char*`) stay strings, they are not
arrays of characters.

`value::empty_array()`, `value::empty_object()` make empty containers; `operator[](key)` on a null value makes it an
object (`v["a"]["b"] = 1`); `v.push(1, "two", true)` appends to an array (a null value becomes an array first).

`json::obj()` writes an object literal: `json::obj({"a", 1})`, `json::obj({{"a", 1}, {"b", std::vector<int>{2}}})`.
The literal `R"({"a": 1})"_json` (`using namespace ashprenger::json::literals;`) parses the text where it stands.

## Reading

* Type tests: `type()`, `is_null()`, `is_boolean()`, `is_number()`, `is_u_number()`, `is_floating()`, `is_number_text()`, `is_string()`, `is_array()`, `is_object()`; `number_text()` gives the original text of a big integer kept with `keep_number_text`.
* Getters (throw `json::error_type` on a wrong type): `as_bool()`, `as_int()`, `as_uint()`, `as_float()` (also integers),
  `as_string(indent = 0, order = sorted)` (the text of a string, the JSON text of anything else), `dump()` (always JSON).
* `as_array()`, `as_object()` give a reference (no copy); `std::move(v).as_object()` moves the object out.
* Array: `size`, `empty`, `begin/end`, `at(i)` (`error_index` outside of the array), `[i]`, `front`, `back`,
  `push_back`, `emplace_back`, `pop_back`, `insert`, `erase`, `reserve`, `clear`.
* Object: `at(key)` (`error_no_key`), `[key]`, `contains`, `find` (pointer or `nullptr`), `size`, `empty`.
* Paths: `at_path("a.b[2].c")` (`error_no_key` / `error_index` / `error_type`), `find_path` (`nullptr`). The non-const
  overloads give a reference: `config.at_path("smtp.port") = 465;`. An empty path is `error_type` (`find_path` returns
  `nullptr`); empty segments around `.` are skipped, as in `set_path`. Keys with `.` or `[` cannot be written in a path -
  use a JSON Pointer: `at_pointer("/a~1b/0")` (`~1` is `/`, `~0` is `~`), `find_pointer`.
* `==` compares deeply; an integer equals the same integer of the other kind.

### `as<T>()`: a value back into the types of the program

| `T` | From |
|---|---|
| any integer, floating-point, `bool`, `std::string` | the value of that type; an integer must fit into `T` |
| `std::vector`, `std::list`, `std::set`, `std::deque`, `std::array`, a container with `push_back` or `insert` | an array; the elements are converted recursively (`as<std::vector<std::vector<int>>>()`); `std::forward_list` and `std::span` are not supported for reading back |
| `std::map`, `std::unordered_map`, another container with `key_type` / `mapped_type` and owning string or integer keys (not `std::string_view` or pointer keys) | an object; a text key that is an integer is parsed (`std::map<int, ...>`) |
| `std::optional<T>` | `null` is an empty optional, anything else is converted to `T` |
| `std::pair<A, B>`, `std::tuple<...>` | an array of that length |
| an `enum` | with `json::enum_names<T>` - its name from a string, or its integer from a number; without the table - its integer (`static_cast<T>(as<std::underlying_type_t<T>>())`) |
| `std::chrono::system_clock::time_point` (also `sys_time<Duration>`) | an ISO 8601 string in UTC (`"2026-12-14T10:20:30Z"`, fractional seconds and `+HH:MM` offsets are accepted on input; output is UTC with `Z`) |
| `std::filesystem::path` | a string |
| a structure with `from_json` | `from_json(const value&, T&)` (see below) |

`as<std::string_view>()` is deliberately a `static_assert` failure: the view would dangle when the value is destroyed;
use `std::string` (a `string_view` can still be passed *to* the API, e.g. `value` construction, `object::find`,
`parse`). For the same reason a map with `std::string_view` or a pointer as its key type is refused by `as<T>()` at
compile time (use `std::string` or an integer as the key).

Enum names (J18):

```cpp
enum class status { seen, unseen };
template <> struct ashprenger::json::enum_names<status> {
    static constexpr std::pair<status, std::string_view> entries[] = {
        {status::seen, "seen"}, {status::unseen, "unseen"}};
};
json::value v = status::seen;          // "seen"
status s = v.as<status>();             // status::seen
```

`std::chrono::system_clock::time_point` values are constructed/printed as ISO 8601 too, so `json::value(now)` is a
string and `value("2026-12-14T10:20:30Z").as<decltype(now)>()` gives the time point.

`get<T>(key, default)` and `object::get` use the same conversions: `doc.get<std::vector<std::string>>("tags", {})`.
`is<T>()` answers whether `as<T>()` would succeed (for a structure with `from_json` it checks only that the value is an
object); `holds<T>()` only asks about the storage (`holds<std::string>()`), it is `false` for every type that is not
stored in the variant.

### The value that may be missing or of another type

```cpp
std::optional<int> first = doc.at("tags").try_at<int>(0);
std::optional<int> maybe = doc.try_as<int>();             // the value itself
std::pair<std::optional<int>, bool> port = doc.try_get<int>("port"); // bool: the key exists, but has another type
std::optional<int> maybe_port = doc.try_get_or<int>("port", 465);    // default if no key, nothing if another type
int port = doc.value_or("smtp.port", 465);                // by a path, too
int second = doc.at("tags").get(1, "-");                  // by an index: the default only if there is no such element
```

`try_get` returns `{value, false}` when the key exists with the asked type, `{std::nullopt, true}` when the key
exists but has another type (`null` included), and `{std::nullopt, false}` when there is no such key. `try_get_or`
returns the member when its type matches the type of the default, the default when the key is missing, and
`std::nullopt` when the member has another type. `try_*` never throws (an `error_type` inside becomes
`std::nullopt`); `get` keeps the strict behaviour: a value of
another type is `error_type`, the default is only for a missing key, `null` or an index out of the array (a non-array
value is `error_type` for `get(index, default)` as well).

## Writing and parsing

* `json::parse(text | istream, options)` returns an `object` (the text must be an object); `json::parse_file(path)` reads
  a file; `json::parse_value(text | istream, options)` takes any JSON (RFC 8259) and returns a `value`, and
  `parse_value_file(path)` does the same from a file.
* `dump(print_options)`, `dump(indent, order, ensure_ascii)` and `as_string(indent, order)` print the text;
  `print_options{.indent = 2, .order = key_order::insertion, .ensure_ascii = true}`:
  * `indent > 0` puts every element of an array and every member of an object on its own line (an empty container stays
    `[]` / `{}`); every nested level adds one `indent`;
  * `key_order::sorted` (the default) prints the keys sorted, `unordered` in the order of the hash table, `insertion`
    in the order they were added in (`object::key_list()`);
  * `ensure_ascii` writes every character above `0x7F` as `\uXXXX` (a surrogate pair above `U+FFFF`); an invalid UTF-8
    byte is written as `\u00XX`, so the result stays 7-bit.
* `json::to_string(value | object, print_options = {})` is the single entry point of the printer (it calls `dump` with
  the same options); `operator<<` writes `dump()` with the default options, because the stream cannot carry
  `print_options` - use `to_string(v, options)` / `dump(options)` when indent, order or `ensure_ascii` are needed.
* `std::format("{}", value)` and `std::format("{:2}", value)` work only when the standard library has `<format>` (an
  optional convenience, not the API). The specifier after `:` is: decimal digits = indent, `a` = `ensure_ascii`,
  `i` = `key_order::insertion` (they can be combined, e.g. `"{:2ai}"`); an unknown character throws
  `std::format_error` (J19). Without `<format>` use `to_string`.
* `operator>>(std::istream&, object | value)` reads the rest of the stream as one document and sets `failbit` instead
  of throwing; a stream with several documents is not split (trailing text is a parse error), so read one document per
  stream. It takes no `parse_options` and has no size limit: for a stream from an untrusted side use
  `parse(stream, parse_options::untrusted())` or `parse_sax`. `object::parse`, `json::parse`, `parse_value` throw
  `error_parsing`.
* Doubles are printed by `std::to_chars`: the shortest text that is read back as the same number, always with `.` or `e`
  (`1.0`, `0.1234567`, `1e+300`); NaN and infinity become `null`.
* The parser checks the strings: valid UTF-8 only (no overlong forms, no surrogates), all the escapes including
  `\uXXXX` and surrogate pairs; control characters must be escaped.

### `parse_options`

| Field | Default | Meaning |
|---|---|---|
| `max_depth` | 512 | deeper nesting is `error_parsing` (the parser is recursive) |
| `max_size` | 0 (no limit) | the number of the values of the document (with `duplicate_key = error` every key is also charged, because the parser keeps it for duplicate detection) |
| `max_string_size` | 0 (no limit) | the length of one string |
| `max_document_size` | 0 (no limit) | the length of the whole text in bytes (a string, a stream, a file, a SAX source); longer is `error_parsing`. A stream or file is read with this limit before the text is parsed |
| `allow_comments` | `false` | `//` and `/* */` outside of the strings |
| `allow_trailing_commas` | `false` | `[1, 2,]` and `{"a": 1,}` |
| `duplicate_key` | `duplicate_keys::last` | `last`, `first` or `error` for a key that is met twice |
| `keep_number_text` | `false` | keep the text of an integer that does not fit into 64 bits (`t_number_text`, `number_text()`) instead of a double |

`max_size`, `max_string_size` and `max_document_size` are the limits for a text from an untrusted side (a mailbox, a
network peer). Their default is 0 = no limit, so for anything that came from the network or a mail file use
`parse_options::untrusted()` (J17):

```cpp
json::parse_options options = json::parse_options::untrusted();
// max_document_size = 16 MiB, max_size = 16M values, max_string_size = 1 MiB, max_depth = 64,
// duplicate_key = duplicate_keys::error
auto document = json::parse(text, options);
```

The decision is: untrusted input always uses `untrusted()`; the limits are ordinary fields of `parse_options`, so a
caller may tighten or relax them when the source is known. In the mail library no JSON is parsed from server
responses (IMAP is parsed by its own parser), so there is no call site to change there yet; any future JSON taken from
a mailbox or a network peer must start with `parse_options::untrusted()`.

### Streaming SAX parser (J14)

`json::parse_sax(std::istream&, sax_handler&, parse_options = {})` and
`json::parse_sax(std::string_view, sax_handler&, parse_options = {})` read a document and call the virtual methods of
`json::sax_handler` as the bytes arrive. No tree is built; the stream is read in 64 KiB chunks and the consumed bytes
are dropped, so the memory stays bounded by the largest string (or number text) and the nesting depth. `json/sax.hpp`
is included by `<ashprenger/json.hpp>`.

| Event | When |
|---|---|
| `on_object_begin()`, `on_object_end()` | `{` and its `}` |
| `on_key(std::string_view)` | a decoded key string, before its value |
| `on_array_begin()`, `on_array_end()` | `[` and its `]` |
| `on_string(std::string_view)` | a decoded string value |
| `on_number(std::string_view)` | the exact number text (`"-0"`, `"1.5e+10"`, `"123456789012345678901234567890"`) |
| `on_boolean(bool)`, `on_null()` | literals |

A `string_view` is valid only while its callback runs; copy it to keep it. `parse_options` work as for the DOM parser:
`max_depth`, `max_size`, `max_string_size`, `max_document_size`, `allow_comments`, `allow_trailing_commas`; `duplicate_keys::error` is
enforced by the SAX parser (with `last`/`first` the handler sees every pair), and with `duplicate_keys::error` every key
is also charged to `max_size`; only a fixed-size fingerprint of each key is retained, so the memory stays bounded. An
exception thrown by a handler ends the parse and reaches the caller unchanged; a syntax error is `json::error_parsing`
with the same line, column and offset.

```cpp
class counter : public json::sax_handler {
public:
    int count {0};
    void on_number(std::string_view) override { ++count; }
};
counter c;
std::ifstream in("huge.json");
json::parse_sax(in, c, json::parse_options::untrusted());     // no tree, bounded memory
```

## Structures of the program

```cpp
struct server_config {
    std::string host;
    int port {0};
    std::vector<std::string> tags;
};

ASHPRENGER_JSON_FIELDS(server_config, host, port, tags)   // writes to_json and from_json

json::value written = json::to_value(config);            // {"host": ..., "port": ..., "tags": [...]}
auto read = written.as<server_config>();                 // the same struct back
auto partial = json::from_value<server_config>(text);    // what is absent stays as it was
```

`ASHPRENGER_JSON_FIELDS(TYPE, fields...)` writes two functions next to the structure (`to_json(value&, const T&)` and
`from_json(const value&, T&)`, found by ADL): a member that is absent or `null` in the text is left untouched, every
other member is converted by `as<T>()`. Up to 12 fields are supported by one macro call; without the macro the two
functions are written by hand (that is what it expands to).

## Writing by a path

```cpp
config.set_path("smtp.port", 587);                    // the intermediate objects must exist
config.emplace_path("imap.tls")["version"] = "1.3";   // the missing objects are created
config.emplace_path("imap.ports[0]", 993);            // a missing array is created too
```

`set_path` writes a member of an existing object or an element of an existing array (the last step may be new; an
empty path is `error_type`); `emplace_path` creates the missing intermediate objects (`[i]` beyond the end of an array
is `error_index`; an empty path is `error_type` here too).
`merge(patch)` is JSON Merge Patch (RFC 7396): an object of the patch is merged member by member, `null` removes a
member, anything else replaces the value.

## Errors (`json/errors.hpp`)

The one family: `json::error` (from `std::runtime_error`) and below it `error_type`, `error_parsing` (with `line()`,
`column()`, `offset()`), `error_no_key` (with `key()`, `path()`) and `error_index : error_no_key` (with `index()`,
`size()`). Catching `json::error` catches all of them; catching `error_no_key` catches an index out of an array too.

The texts name what is wrong: `Expected: string, got: integer.` (`error_type`, with `path()` and the path in the text:
`(at "a.b")`), `Key not found: smtp (at "smtp")`, `index 3 of an array of 2`,
`Parsing error at line 3, column 7: ':' is expected.`

A value of another type, a missing key and an index out of an array throw `json::error_type` / `json::error_no_key` /
`json::error_index`, **not** `std::out_of_range`: `at()` and `back()` no longer throw the exception of the standard
library, so a caller that catches the errors of this library sees every failure of the reading.

## Tests

`tests/json_test.cpp` (CTest `json_unit`): the unit tests of the parser, the containers, the conversions, the errors,
the printing, the options and the streams. `tests/run_json_test_suite.sh <json_test>` downloads
[JSONTestSuite](https://github.com/nst/JSONTestSuite) and checks the parser over its corpus (y_ accepted, n_ refused,
i_ without a crash).

---

---

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
Author: Alexander Shprenger <alexander@shprenger.com>
License: MIT (see [LICENSE](../LICENSE)).

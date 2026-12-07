# Style and checks

The tool configurations are the reference: `.clang-format` and `.cmake-format` for layout, `.clang-tidy` for the
clang-tidy checks and their options (its deny-list is deliberate and says why; clangd reads the same file), `.clangd`
for the clangd-only settings, `.cspell.yml` for spelling (add real project terms to its `words` list). CI runs the
three checks below; run them before committing. The `static_analysis` target runs cppcheck when it is installed.

    git ls-files '*.cpp' '*.hpp' '*.h' '*.c' | xargs clang-format --dry-run --Werror
    git ls-files '*CMakeLists.txt' '*.cmake' | grep -v CPM.cmake | xargs cmake-format --check
    npx --yes cspell@9.4.0 --no-progress "**/*.{md,c,cpp,hpp,h,cmake,txt,json,yml}"

clang-tidy is not a CTest gate; run it over the files the build compiles, with the frozen server and its command
sources left out (they do not compile until the web API returns, and tidy needs the file in the compile database —
on a machine without SoapySDR, drop `plugins/soapysdr/` from the list too):

    git ls-files '*.cpp' '*.c' | grep -vE 'core/server/|serve\.cpp|token\.cpp|ut_server\.cpp|ut_security\.cpp' | xargs clang-tidy -p build/native-linux --quiet

Headers are checked as parts of the translation units that include them; a `NOLINT` in a header, as in `plugin.h`,
silences a false positive in every one of them. include-cleaner advice computed on a newer libstdc++ can demand or
drop an include that the minimum GCC needs: keep the include the minimum toolchain needs, not the one the advice
names.

Rules no tool checks:

- names carry their unit (`center_hz`, `reference_level_dbm`);
- data members have no prefix or suffix (`sweep_time_s`, not `sweep_time_s_` or `m_sweep_time_s`);
- a driver keeps the names of the API it wraps (a vendor's C functions, SoapySDR's camelCase);
- a function that returns a value is `[[nodiscard]]`; a result that is not needed is consumed with `std::ignore =` and
  a comment saying why;
- a function that answers a yes/no question is named as one (`is_connected`, `has_preamp`);
- a class definition holds declarations only; a function that must be inline is defined after the class, marked
  `inline`;
- a header carries only what its users need: constants and helpers used by one source file live in that file's
  anonymous namespace;
- an unused parameter keeps its name and is consumed with `std::ignore = name;` at the top of the body;
- an `std::expected`, `std::optional` or pointer is tested explicitly (`has_value()`, `== nullptr`), never with `!` or
  as a bare condition;
- a `NOLINT`, `NOLINTNEXTLINE` or `NOLINTBEGIN` names its check and gives the reason in the same comment. It is for code
  that follows an outside interface (a vendor C API, SoapySDR, POSIX) or a false positive, not for a finding that a
  rewrite would fix;
- the top-level `CMakeLists.txt` holds only `project`, options, `include` and `add_subdirectory`; headers go through
  `target_sources` `FILE_SET`, never `target_include_directories`; the language standard comes from
  `target_compile_features`; target names are snake_case; CMake variables have no leading `_`;
- `core/` and `plugins/` define only the product's targets; helper targets for tests live in `tests/`.

## Documentation

Every function except an override gets a Doxygen `/** */` block: the brief, then the `@param`
lines, then `@return` and `@throws` where they apply, with an empty ` *` line between these sections. Every other
comment, including general notes in a header, is a plain `//` comment or a block of them; C sources and `plugin.h`
use `/* */`. Header comments document the
API and never refer to files in `doc/`; documents describe behavior. Comments and documents state only what the code,
presets and tool configurations do not make obvious, and never walk through what a test does. Status columns in tables
use ✅ and ❌. Match the style of the existing documents. Each fact has one owner:

- `README.md` covers what the project is, building and first use, and the license in at most two paragraphs;
- the vision, scope and principles go in `doc/vision.md`;
- user-visible behavior goes in `doc/functional/`, updated in the same commit as the code;
- phases, risks and open decisions go in `doc/roadmap.md`; a decision taken moves into the document it concerns;
- design reasons go in a comment next to the code, or in `doc/development/architecture.md` if they span files.

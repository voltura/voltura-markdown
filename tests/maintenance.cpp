#include "code-syntax.h"
#include "editor-analysis.h"
#include "images.h"
#include "reader-navigation.h"
#include "search.h"
#include "writing-stats.h"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace vm;

struct Checks {
    unsigned failures = 0;
    void operator()(bool ok, const char *description) {
        if (!ok) {
            ++failures;
            std::cerr << "Regression " << description << '\n';
        }
    }
};

void tables(Checks &check) {
    std::wstring compact = L"|a|b|\n|-|-|\n|x|y|";
    for (auto block : {L"- one | two", L"> one | two", L"    one | two"}) {
        auto source = compact + L"\n" + block;
        auto edit = editTable(source, 1, TableAction::Right);
        check(edit && edit->length == compact.size() + 1 &&
                  !editTable(source, source.size(), TableAction::DeleteRow),
              "001 table commands respect following blocks containing pipes");
    }
    check(!editTable(L"Time\n:--:\nInfo", 2, TableAction::Center),
          "002 a delimiter without a pipe cannot turn prose into a table");
    auto comment = L"<!--\n" + compact + L"\n-->";
    check(!editTable(comment, comment.find(L"y"), TableAction::DeleteColumn),
          "003 table commands leave literal examples in HTML comments untouched");
    auto quote = editTable(L"> |a|b|\n> |-|-|\n> |x|y|", 5, TableAction::Right);
    check(quote && quote->replacement == L"> | a | b |\n> | - | ---: |\n> | x | y |",
          "004 quoted tables retain the quote on every row");
    auto list = editTable(L"- |a|b|\n  |-|-|\n  |x|y|", 4, TableAction::AddRow);
    check(list && list->replacement == L"- | a | b |\n  | - | - |\n  | Cell | Cell |\n  | x | y |",
          "005 a list marker on the header is not a data cell or a repeated prefix");
    auto edit = editTable(compact, compact.find(L"y"), TableAction::Right);
    check(edit && edit->selection == edit->replacement.find(L"y"),
          "006 reformatting a compact table keeps the caret in the edited cell");
    auto fromPipe = editTable(compact, compact.find(L"|x"), TableAction::Right);
    check(fromPipe && fromPipe->replacement.find(L"| ---: | - |") != std::wstring::npos,
          "a caret on the first pipe targets the first column");
    auto longRow = compact + L"\n|" + std::wstring(32768, L'x') + L"|y|";
    check(!editTable(longRow, 1, TableAction::AddColumn), "preserve the table command line-length limit");
    auto prefixed = L"😀 and å\n\n" + compact;
    auto unicode = editTable(prefixed, prefixed.find(L"|y"), TableAction::Center);
    check(unicode && unicode->start == prefixed.find(L"|a") && unicode->length == compact.size(),
          "table range offsets account for non-ASCII text before the table");
    auto shortHeader = editTable(L"| Title |\n| - | - |\n| x | y |", 22, TableAction::Right);
    check(shortHeader && shortHeader->replacement.find(L"| Title |  |") == 0,
          "007 use delimiter columns even with a short header");
    for (auto following : {L"# Heading", L"~~~js\ncode\n~~~", L"<div>Next</div>"}) {
        auto doc = parse(compact + L"\n" + following);
        check(doc.blocks.size() >= 3 && doc.blocks[2].kind != Kind::Table &&
                  doc.text.find(L"~~~") == doc.text.npos,
              "008 a table ends before a following heading, code fence or HTML block");
    }
}

void validation(Checks &check) {
    std::atomic_bool cancel = false;
    auto warnings = [&](std::wstring source) { return validateDraft(parse(std::move(source)), cancel); };
    check(warnings(L"~~~\n\n\n~~~\n").empty(), "009 blank lines in a closed code fence cause no warning");
    auto issues = warnings(L"> ~~~\n> body\nordinary prose ~~~\n");
    check(issues.size() == 1 && issues[0].offset == 2,
          "010 a tilde run in subsequent prose cannot close a quoted code block");
    auto doc = parse(L"> ~~~\n> body\n~~~\noutside\n~~~\n");
    check(doc.blocks.size() == 2 && doc.blocks[1].kind == Kind::Code && !doc.blocks[1].quote &&
              doc.text.find(L"outside") != doc.text.npos,
          "011 a fence outside the opening quote starts a separate code block");
    issues = warnings(L"[a][ref] [b][ref]\n\n[ref]: #absent\n");
    check(issues.size() == 1 && issues[0].offset == 26,
          "012 a broken reference definition has only one source warning");
    std::wstring source;
    for (int i = 0; i < 505; ++i)
        source += L"[x](#missing)\n";
    source += L"\n~~~\n";
    issues = warnings(source);
    check(issues.size() == 501 && issues[499].line == 500 && issues.back().message.starts_with(L"6 "),
          "013 the first 500 warnings are retained in source order");
    check(!issues.empty() && !issues.back().line && !issues.back().length,
          "014 the omitted count is not a navigable error on line one");
    auto outline = sourceOutline(L"# One&#10;Two&#13;Three");
    check(outline.size() == 1 && outline[0].title == L"One Two Three",
          "015 heading entities cannot inject line breaks into single-line outline rows");
    auto longTitle = std::wstring(511, L'x');
    outline = sourceOutline(L"# " + longTitle + L"😀*tail*");
    check(outline.size() == 1 && outline[0].title == longTitle,
          "016 truncating before a surrogate pair cannot splice in a later span");
}

void authoring(Checks &check) {
    auto heading = [](std::wstring source, size_t caret, unsigned level) {
        auto edit = insertMarkdown(source, caret, caret, Insert::Heading, level);
        source.replace(edit.start, edit.length, edit.replacement);
        return source;
    };
    check(heading(L"> 1. ## Existing", 8, 3) == L"> 1. ### Existing" &&
              heading(L"- # Listed", 4, 0) == L"- Listed" && heading(L"- Listed", 4, 2) == L"- ## Listed" &&
              heading(L"- Title\n  ====", 3, 2) == L"- ## Title",
          "017 changing heading level preserves list membership");
    check(heading(L"~~~\n## literal\n~~~", 8, 0) == L"~~~\n## literal\n~~~",
          "018 Normal text leaves hash-prefixed code alone");
    auto doc = parse(heading(L"Ticket ###", 2, 2));
    check(doc.text == L"Ticket ###\n", "019 heading conversion retains visible trailing hashes");
    doc = parse(heading(L"# # Visible", 5, 0));
    check(doc.blocks.size() == 1 && doc.blocks[0].kind == Kind::Paragraph && doc.text == L"# Visible\n",
          "020 removing heading markup does not expose a second heading");
    for (std::wstring title : {L"---", L"> Visible", L"- [x] text", L"1. Title", L"~~~"}) {
        doc = parse(heading(L"# " + title, 2, 0));
        check(doc.blocks.size() == 1 && doc.blocks[0].kind == Kind::Paragraph && doc.text == title + L"\n",
              "020 Normal text preserves a title which resembles another block marker");
    }
    doc = parse(heading(L"- # Task\n  ---", 4, 0));
    check(doc.blocks.size() == 2 && doc.blocks[0].listItem && doc.blocks[1].kind == Kind::Rule,
          "020 a following rule stays inside the same list item");
    auto outline = sourceOutline(heading(L"First\nsecond\n=====", 3, 3));
    check(outline.size() == 1 && outline[0].title == L"First second" && outline[0].level == 3,
          "021 a multiline Setext title stays one heading when changing level");
    auto edit = insertMarkdown(L"First\n\nSecond", 0, 13, Insert::Heading, 2);
    check(edit.replacement == L"## First\n\n## Second",
          "022 blank separators do not become phantom headings");
    auto enter = [](std::wstring line) {
        auto next = continueMarkdown(line, line.size());
        if (next)
            line.replace(next->start, next->length, next->replacement);
        return line;
    };
    check(enter(L"> > ") == L"> ", "023 Enter exits only the innermost empty quotation");
    check(enter(L"- [x]") == L"" && enter(L"1. [ ]") == L"",
          "024 an empty task ends even without a trailing space");
    check(enter(L"- 3. nested") == L"- 3. nested\n  4. " &&
              enter(L"1. - [x] done") == L"1. - [x] done\n   - [ ] ",
          "025 Enter continues the inner marker of a nested list");
    auto state = scanFenceLine(L"- 1. ~~~", {});
    check(state.marker == L'~' && state.indent == 5 && scanFenceLine(L"     - item", state).marker &&
              !scanFenceLine(L"     ~~~", state).marker,
          "026 a fenced block inside nested lists protects its code from smart Enter");
    state = scanFenceLine(L"> ~~~", {});
    check(!scanFenceLine(L"", state).marker, "027 a missing quote on a blank line ends quoted code");
    edit = insertMarkdown(L"one\n\ntwo", 0, 8, Insert::Bold);
    doc = parse(edit.replacement);
    check(doc.text == L"one\ntwo\n" && doc.blocks.size() == 2 &&
              std::all_of(doc.blocks.begin(), doc.blocks.end(),
                          [](const Block &b) { return !b.runs.empty() && (b.runs[0].style & Bold); }),
          "028 emphasis across paragraph breaks applies to both paragraphs");
}

size_t occurrences(std::string_view text, std::string_view find) {
    size_t count = 0;
    for (size_t i = 0; (i = text.find(find, i)) != text.npos; i += find.size())
        ++count;
    return count;
}

void exportAndNavigation(Checks &check) {
    auto output = [](std::wstring source) { return exportHtml(parse(std::move(source))); };
    auto html = output(L"[![alt](image.png)](unsupported:thing)");
    check(html.find("<img ") != html.npos && html.find("<a href=") == html.npos,
          "029 an image with an unsupported link does not link back to the exported page");
    html = output(L"<pre><code>abc</code></pre>");
    check(html.find("<pre><code>abc</code></pre>") != html.npos, "030 preformatted code is wrapped once");
    html = output(L"A|B\n---|---\n" + std::wstring(9100, L'a') + L"|" + std::wstring(8500, L'b'));
    check(occurrences(html, "<tr>") == 2 && html.find(std::string(9100, 'a')) != html.npos &&
              html.find(std::string(8500, 'b')) != html.npos,
          "031 export rejoins the cells in a long Markdown row");
    html = output(L"<table><tr><td>A</td></tr></table><table><tr><td>B</td></tr></table>");
    check(occurrences(html, "<table>") == 2, "032 export keeps adjacent HTML tables separate");
    html = output(L"<table><thead><tr><th>A</th></tr></thead><tfoot><tr><td>B</td></tr></tfoot></table>");
    check(html.find("<thead><tr>") != html.npos && html.find("<tfoot><tr>") != html.npos,
          "033 export retains row groups on tables without spans");
    for (auto source : {L"> a | b\n> ---|---\n> x | y\n", L"> <table><tr><td>word</td></tr></table>",
                        L"> <table><tr><td colspan=2>word</td></tr></table>"}) {
        html = output(source);
        check(occurrences(html, "<blockquote>") == 1 && html.find("<blockquote><table>") != html.npos &&
                  html.find("</table></blockquote>") != html.npos,
              "034 quotes enclose the entire table instead of disappearing or repeating inside cells");
    }
    html = output(L"<table><caption>Title</caption><tr><td>Cell</td></tr></table>");
    check(html.find("<table><caption>") != html.npos && html.find("Title") < html.find("</caption>"),
          "035 simple tables keep their caption inside the table");
    html = output(L"# Hello ![pic](a.png) World\n");
    check(html.find("Hello <img ") != html.npos && html.find("> World</h1>") != html.npos,
          "036 a heading containing an image stays a single heading in HTML");
    DocumentOutline index;
    auto longTitle = std::make_shared<Document>(parse(L"# " + std::wstring(18000, L'a')));
    check(index.get(longTitle).size() == 1, "037 a long heading is listed once in the reader outline");
    html = output(L"# Fn-1\n\ntext[^d]\n\n[^d]: detail\n");
    check(occurrences(html, "id=\"fn-1\"") == 1 && html.find("href=\"#fn-1-1\"") != html.npos &&
              html.find("<p id=\"fn-1-1\">") != html.npos,
          "038 footnote links reach their definition even when a heading uses its default ID");
    auto doc = parse(L"# A<img width='12' height='12' src='test' alt=''>B\n");
    check(doc.blocks[0].anchor && *doc.blocks[0].anchor == L"ab",
          "039 an empty-alt inline icon does not inject a layout placeholder into heading IDs");
    doc = parse(L"[A](other\\&copy;.md)");
    check(!doc.blocks[0].runs.empty() && doc.blocks[0].runs[0].link == L"other&copy;.md",
          "040 escaped ampersands in Markdown destinations stay literal");
    auto roundTrip = parse(fromUtf8(output(L"~~~cpp\nint x;\n~~~\n")));
    auto code = std::find_if(roundTrip.blocks.begin(), roundTrip.blocks.end(),
                             [](auto &b) { return b.kind == Kind::Code; });
    check(code != roundTrip.blocks.end() && code->language && *code->language == L"cpp",
          "041 reopening exported code preserves its language label");
    auto outline = sourceOutline(L"# Hello <img src='ok' alt='World'>");
    check(outline.size() == 1 && outline[0].title == L"Hello World",
          "042 the editor outline includes HTML image alt text");
    doc = parse(L"a\n\n##\n\n~~~\n~~~\n\n---\n", nullptr, 0xffffffff, true);
    check(doc.sourceStarts == std::vector<uint32_t>{0, 3, 7, 16},
          "043 text-free preview blocks jump to their own source lines");
    doc = parse(L"<h1>A<img width='50' height='50' alt='Big' src='test'>B</h1>");
    check(doc.blocks[0].anchor && *doc.blocks[0].anchor == L"abigb",
          "044 an HTML heading ID includes its image and following text");
    html = output(L"<ol><li><p>First</p></li><li><p>Second</p></li></ol>");
    check(html.find("<li><p>First</p>") != html.npos && html.find("<p></p>") == html.npos,
          "045 HTML paragraph lists do not gain blank first paragraphs");
    doc = parse(L"<p><a>plain</a></p>");
    check(doc.blocks[0].runs.empty(), "046 an anchor without href does not underline plain text");
}

void files(Checks &check, const std::filesystem::path &folder) {
    auto blocks = sourceBlocks(std::wstring(8191, L'a') + L"\r\nlast");
    check(blocks.size() == 2 && blocks[0].length == 8191 && blocks[1].length == 6,
          "047 source chunks never split a Windows line break");
    auto save = [&](std::string bytes, std::wstring draft) {
        auto path = folder / L"maintenance-save.md";
        {
            std::ofstream file(path, std::ios::binary);
            file << bytes;
        }
        auto before = readBaseline(path);
        auto result = saveDraft(path, draft, before, before);
        if (result.status == SaveResult::Saved && readBaseline(path).bytes != result.baseline.bytes)
            throw std::runtime_error("Saved result does not match disk");
        return result;
    };
    auto result = save("alpha\r\nbeta\ngamma\r\n", L"alpha\nBETA\ngamma\n");
    check(result.status == SaveResult::Saved && result.baseline.bytes == "alpha\r\nBETA\ngamma\r\n",
          "048 changing line text preserves its original break in a mixed file");
    result = save("a\r\nb\nc\r\nd\r\n", L"b\na\nb\nc\nd\n");
    check(result.status == SaveResult::Saved && result.baseline.bytes == "b\r\na\r\nb\nc\r\nd\r\n",
          "049 inserting a duplicate line cannot steal the original line ending");
    result = save("test", L"\ufefftest");
    check(result.status == SaveResult::Saved && decode(result.baseline.bytes) == L"\ufefftest",
          "050 a leading zero width no-break space survives saving and reopening UTF-8");
    auto original = std::string("\xff\xfe\x61\x00", 4);
    result = save(original, std::wstring(1, (wchar_t)0xd800));
    check(result.status == SaveResult::Failed &&
              readBaseline(folder / L"maintenance-save.md").bytes == original,
          "051 an incomplete surrogate cannot be written to a UTF-16 destination");
    auto doc = parse(L"[name](r%C3%A4ksm%C3%B6rg%C3%A5s.md)");
    doc.path = folder / L"source.md";
    auto html = exportHtml(doc);
    check(html.find("r%C3%A4ksm%C3%B6rg%C3%A5s.md") != html.npos,
          "052 local HTML export URLs use UTF-8 for non-ASCII path segments");
    auto rebase = [&](std::wstring_view value) {
        return rebaseLocalLinks(value, folder / L"source.md", folder / L"sub/copy.md");
    };
    check(rebase(L"<div><xmp><img src='literal.png'></xmp></div>") ==
              L"<div><xmp><img src='literal.png'></xmp></div>",
          "053 Save As leaves raw text examples inside HTML literal elements unchanged");
    check(rebase(L"<img src='  picture.png  '>") == L"<img src='../picture.png'>",
          "054 Save As trims HTML URL padding before computing local paths");
    auto picture =
        rebaseLocalLinks(L"<picture><source srcset='light.png 1x'><img src='fallback.png'></picture>",
                         folder / L"one,two/a.md", folder / L"copy.md");
    check(picture.find(L"one%2Ctwo/light.png 1x") != picture.npos,
          "055 a comma in the original folder cannot split a rebased picture source");
    std::atomic_bool cancel = false;
    doc = parse(L"![image](./)");
    doc.path = folder / L"source.md";
    check(validateDraft(doc, cancel).size() == 1, "056 an image pointing to a directory is not a valid file");
    auto path = folder / L"maintenance.draft";
    {
        std::ofstream file(path, std::ios::binary);
        file << "VMD-DRAFT-2\n0" << '\0' << "bad\n1\nx";
    }
    bool rejected = false;
    try {
        DraftRecovery::read(path);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    check(rejected, "057 reject a corrupted recovery length with a hidden suffix");
    doc = parse(L"![photo](old%20name.png)");
    doc.path = folder / L"source.md";
    auto asHtml = exportHtml(doc);
    auto reloaded = parse(fromUtf8(asHtml));
    check(!reloaded.blocks.empty() && reloaded.blocks[0].image &&
              reloaded.blocks[0].image->url.find(L"file:") == std::wstring::npos &&
              reloaded.blocks[0].image->url.find(L"old%20name.png") != std::wstring::npos,
          "058 the reader can resolve a local image in its own exported HTML");
}

void wordsAndMarkers(Checks &check) {
    std::atomic_bool cancel = false;
    auto text = L"𐐀cat cat𠀀 😀cat😀";
    auto found = indexMatches(text, L"cat", cancel, {false, true});
    check(found.count.total == 1 &&
              replaceMatches(text, L"cat", L"dog", false, true, cancel) == L"𐐀cat cat𠀀 😀dog😀",
          "068 whole word search and replacement respect letters outside the basic multilingual plane");
    auto stats = writingStats(L"𐐀𐐨 𠀀 𝟜 😀", 0, 4, cancel);
    check(stats.words == 3 && stats.selectedWords == 1 && stats.selectedCharacters == 2,
          "069 statistics count non-BMP letters and digits as words without counting emoji");
    auto sparse = indexMatches(std::wstring(32000, L'a'), L"a", cancel);
    std::vector<uint32_t> markers;
    sparse.markers([&](uint32_t at) { markers.push_back(at); });
    check(!markers.empty() && markers.size() <= MatchIndex::markerLimit && markers.front() == 0 &&
              markers.back() == 31999 && sparse.seek(30001, false) == 30001,
          "070 scrollbar sampling stays bounded before the dense search index kicks in");
    std::wstring lines;
    for (unsigned i = 0; i < MatchIndex::markerLimit; ++i)
        lines += L"a\n";
    lines.append(1000000, L'b');
    lines += L"\n";
    for (unsigned i = 0; i < 45; ++i)
        lines += L"a\n";
    auto tail = indexMatches(lines, L"a", cancel);
    check(tail.lines.size() >= 2 && tail.lines.size() <= MatchIndex::markerLimit &&
              tail.lines.back() == tail.totalLines - 2 &&
              tail.lines[tail.lines.size() - 2] + 4 >= tail.lines.back(),
          "071 a long line cannot erase the trailing cluster of editor search markers");
}

void linksAndHtml(Checks &check, const std::filesystem::path &folder) {
    std::atomic_bool cancel = false;
    {
        std::ofstream file(folder / L"local.svg");
        file
            << R"(<svg xmlns="http://www.w3.org/2000/svg" width="12" height="9"><rect width="12" height="9"/></svg>)";
    }
    bool loaded = false;
    try {
        auto image =
            imageForExport(L"local.svg?next=https://example.com/", (folder / L"x.md").wstring(), cancel);
        loaded = image.ready && !image.failed && image.width == 12 && image.height == 9;
    } catch (const std::exception &) {
    }
    check(loaded, "072 a URL in an ignored query does not prevent loading a local picture");
    std::wstring example = L"[unused]: link.md \"![sample]\"\n\n![](real.png)\n";
    auto doc = parse(example, nullptr, 0xffffffff, true);
    check(doc.sourceStarts.size() == 1 && doc.sourceStarts.front() == example.find(L"![](real"),
          "073 preview image navigation skips lookalikes in unused reference titles");
    doc = parse(L"<div><img data:src='wrong.png' src='real.png'></div>");
    check(!doc.blocks.empty() && doc.blocks[0].image && doc.blocks[0].image->url == L"real.png",
          "074 a colon in a custom HTML attribute cannot override the real image source");
    doc = parse(L"# Topic\n\n<h3 id='topic'>Second</h3>\n\n# Topic");
    check(doc.blocks.size() == 3 && doc.blocks[1].anchor && *doc.blocks[1].anchor == L"topic-1" &&
              doc.blocks[2].anchor && *doc.blocks[2].anchor == L"topic-2",
          "075 an explicit HTML ID colliding with an earlier heading still gets a unique target");
    doc = parse(L"<picture><source media='(prefers-color-scheme:da rk)' srcset='wrong.png'>"
                L"<img src='ok.png'></picture>");
    check(!doc.blocks.empty() && doc.blocks[0].image && doc.blocks[0].image->source(true) == L"ok.png",
          "077 invalid media tokens cannot override the fallback picture");
}

void syntaxAndInsertion(Checks &check) {
    auto state = scanFenceLine(L"- > ~~~cpp", {});
    check(state.marker == L'~' && scanFenceLine(L"  > - code", state).marker &&
              !scanFenceLine(L"  > ~~~", state).marker && !scanFenceLine(L"- next", state).marker,
          "078 a quotation inside a list protects its fenced code from list completion");
    check(syntaxSpans(L"#tag").empty() && syntaxSpans(L"####### Heading").empty() &&
              !syntaxSpans(L"###\tHeading").empty(),
          "079 hashtags and seven hashes are not ATX headings");
    check(syntaxSpans(L"> fragment", {}, true).empty() && syntaxSpans(L"# fragment", {}, true).empty(),
          "080 scrolling horizontally cannot turn the middle of prose into a new block");
    check(!syntaxSpans(L"+ bullet").empty() && !syntaxSpans(L"12) item").empty() &&
              !syntaxSpans(L"3.\titem").empty(),
          "081 source list highlighting includes plus and ordered markers");
    check(syntaxSpans(LR"(\*literal\* and \[text\] \_ \~)").empty(),
          "082 escaped punctuation stays plain in the source editor");
    std::wstring code = L"\x60\x60 hello \x60 *world* \x60\x60";
    auto spans = syntaxSpans(code);
    check(spans.size() == 1 && spans.front().color == 2 && spans.front().length == code.size(),
          "083 inline code uses matching backtick runs around embedded punctuation");
    std::wstring statement = LR"(const s = "\"//literal"; // comment)";
    spans = syntaxSpans(statement, {L'~', 3});
    check(!spans.empty() && spans.back().color == 3 && statement.substr(spans.back().start) == L"// comment",
          "084 escaped quotes cannot start a false line comment in source code");
    auto html = exportHtml(parse(L"[one **two** three](#end)\n\n# End"));
    auto link = html.find("<a href=\"#end\">");
    check(link != html.npos && html.find("<a href=", link + 1) == html.npos,
          "085 a formatted link exports as one accessible tab stop");
    auto edit = insertMarkdown(L"", 0, 0, Insert::Image, 0, 0, L"", L"decorative.png");
    check(edit.replacement == L"![](<decorative.png>)" && edit.selected == 0,
          "086 leaving the optional alt text blank does not create a visible text placeholder");
}

void drafts(Checks &check, const std::filesystem::path &folder) {
    // All enumeration and writes stay inside the test fixture.
    struct LocalFolder {
        wchar_t old[32768]{};
        explicit LocalFolder(const std::filesystem::path &path) {
            GetEnvironmentVariableW(L"LOCALAPPDATA", old, 32768);
            if (!SetEnvironmentVariableW(L"LOCALAPPDATA", path.c_str()))
                throw std::runtime_error("Cannot redirect recovery for the test");
        }
        ~LocalFolder() {
            SetEnvironmentVariableW(L"LOCALAPPDATA", old[0] ? old : nullptr);
        }
    } local(folder / L"maintenance-recovery");
    DraftRecovery writer;
    writer.write(L"unchanged", {});
    bool rejected = false;
    try {
        writer.write(std::wstring(1, (wchar_t)0xd801), {});
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    bool intact = false;
    for (auto &entry : std::filesystem::directory_iterator(DraftRecovery::folder()))
        if (entry.path().filename().wstring().starts_with(std::to_wstring(GetCurrentProcessId()) + L"-"))
            intact = DraftRecovery::read(entry.path()).text == L"unchanged";
    writer.clear(true);
    check(rejected && intact,
          "088 an incomplete character cannot silently replace the last good recovery checkpoint");
    auto path = DraftRecovery::folder() / L"invalid.draft";
    {
        std::ofstream out(path, std::ios::binary);
        out << "VMD-DRAFT-2\n0\n3\na" << '\0' << 'b';
    }
    auto offered = DraftRecovery::list();
    check(std::none_of(offered.begin(), offered.end(), [&](auto &draft) { return draft.snapshot == path; }),
          "089 recovery skips a preview containing a null that the editor cannot open");
    std::filesystem::remove(path);
}

void codeSamples(Checks &check) {
    auto has = [](std::wstring_view text, std::wstring_view lang, std::wstring_view value, CodeColor color) {
        for (auto token : codeTokens(text, lang))
            if (token.color == color && text.substr(token.start, token.length) == value)
                return true;
        return false;
    };
    constexpr auto number = CodeColor::Number, comment = CodeColor::Comment, keyword = CodeColor::Keyword;
    check(has(L"42.ToString()", L"cs", L"42", number) && has(L"1..10", L"pwsh", L"1", number) &&
              has(L"1..10", L"pwsh", L"10", number),
          "090 numeric highlighting stops before member access and range operators");
    check(has(L"return .25e-2;", L"js", L".25e-2", number) && has(L"(.5f)", L"cs", L".5f", number),
          "091 highlight the leading decimal point of a fractional literal");
    check(has(L"echo $env:Path", L"pwsh", L"$env:Path", CodeColor::Variable) &&
              has(L"echo ${item#1}; return", L"powershell", L"${item#1}", CodeColor::Variable),
          "092 scoped and braced PowerShell variables stay intact");
    check(has(L"echo `#literal; return", L"ps1", L"return", keyword),
          "093 a PowerShell escape keeps a literal hash from starting a comment");
    check(has(L"SELECT [order]] -- label] FROM tab", L"sql", L"FROM", keyword) &&
              !has(L"SELECT [order] FROM tab", L"sql", L"order", keyword),
          "094 bracketed SQL identifiers do not start comments or keywords");
    check(
        has(L"/* outer /* nested */ SELECT */ FROM tab", L"sql", L"/* outer /* nested */ SELECT */", comment),
        "095 a nested SQL block comment lasts through the outer closing delimiter");
    check(has(L"const re = /[//]/g; return true;", L"js", L"return", keyword) &&
              has(L"const x = a / b; // division", L"js", L"// division", comment),
          "096 JavaScript regex character classes cannot swallow the rest of the line as a comment");
    check(has(L"// note\\\nreturn 1;\nreturn 2;", L"cpp", L"// note\\\nreturn 1;", comment),
          "097 a backslash continues a C++ line comment onto the next physical line");
    check(has(L"echo $'can\\'t'; if true; then", L"bash", L"if", keyword),
          "098 escaped quotes in Bash ANSI-C strings do not hide the next command");
    check(!has(L"int @class = 2;", L"cs", L"class", keyword),
          "099 a verbatim C# identifier is not a keyword");
    check(has(L"broken = 'unfinished\nreturn 1", L"python", L"return", keyword) &&
              has(L"v = '''one\nreturn\n'''", L"python", L"'''one\nreturn\n'''", CodeColor::String) &&
              has(L"const x = 'unfinished\n// next", L"js", L"// next", comment),
          "100 an unfinished single-line string does not hide later lines of code");
}
} // namespace

void maintenanceRegressions(const std::filesystem::path &folder) {
    Checks check;
    (void)folder;
    tables(check);
    validation(check);
    authoring(check);
    exportAndNavigation(check);
    files(check, folder);
    wordsAndMarkers(check);
    linksAndHtml(check, folder);
    syntaxAndInsertion(check);
    drafts(check, folder);
    codeSamples(check);
    if (check.failures)
        throw std::runtime_error(std::to_string(check.failures) + " maintenance checks failed");
}

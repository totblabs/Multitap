// What sanitizeHtmlFormat lets through of a copied table, without a clipboard: the shapes are those spreadsheets, browsers and Word
// write (their marks stand in different places), and what an older Multitap passed on.
#include "clipboard.hpp"
#include <cstdio>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace clip = multitap::clipboard;
namespace {
int checks = 0;
void require(bool good, const std::string& what) { ++checks; if (!good) throw std::runtime_error(what); }

// "HTML Format" with the marks where `html` has them, and what stands between the header's last line and the document.
std::vector<uint8_t> copied(const std::string& html, const std::string& between = "") {
  const std::string start = "<!--StartFragment-->", end = "<!--EndFragment-->";
  const auto header = [](size_t a, size_t b, size_t c, size_t d) {
    char buffer[200]; snprintf(buffer, sizeof(buffer), "Version:1.0\r\nStartHTML:%010zu\r\nEndHTML:%010zu\r\nStartFragment:%010zu\r\nEndFragment:%010zu\r\nSourceURL:file:///C:/a.xlsx\r\n", a, b, c, d);
    return std::string(buffer);
  };
  const size_t size = header(0, 0, 0, 0).size() + between.size(), from = html.find(start), to = html.find(end);
  if (from == std::string::npos || to == std::string::npos) throw std::runtime_error("the test's own HTML has no marks");
  const std::string whole = header(size, size + html.size(), size + from + start.size(), size + to) + between + html;
  return std::vector<uint8_t>(whole.begin(), whole.end());
}
size_t offset(const std::string& text, const char* key) { return size_t(std::stoull(text.substr(text.find(key) + std::string(key).size(), 10))); }
// The fragment a program that pastes reads by the offsets, after checking that the marks stand at them.
std::string fragment(const std::vector<uint8_t>& payload) {
  const std::string text(payload.begin(), payload.end()), start = "<!--StartFragment-->", end = "<!--EndFragment-->";
  const size_t from = offset(text, "StartFragment:"), to = offset(text, "EndFragment:"), html = offset(text, "StartHTML:");
  require(offset(text, "EndHTML:") == text.size() && text.compare(html, 6, "<html>") == 0, "The document's offsets are wrong");
  require(text.compare(from - start.size(), start.size(), start) == 0 && text.compare(to, end.size(), end) == 0, "The fragment's offsets are wrong");
  return text.substr(from, to - from);
}
std::string cleaned(const std::string& html, const std::string& between = "") {
  const auto once = clip::sanitizeHtmlFormat(copied(html, between));
  // Both sides clean a copy, and the other side may be a version older or newer: the second time changes nothing.
  require(clip::sanitizeHtmlFormat(once) == once, "Cleaning a cleaned copy changed it");
  return fragment(once);
}
void same(const std::string& got, const std::string& wanted, const char* what) { require(got == wanted, std::string(what) + "\n  got    " + got + "\n  wanted " + wanted); }

void excel() {
  // As Excel writes it: the table's start tag stands before the mark. The document's first line holds a colon, as a header's line does.
  const std::string html = "<html xmlns:x=\"urn:schemas-microsoft-com:office:excel\">\r\n<head>\r\n<meta name=Generator content=\"Microsoft Excel 15\">\r\n<style>\r\n<!--table\r\n\t{mso-displayed-decimal-separator:\"\\.\";}\r\n"
      ".xl65\r\n\t{mso-number-format:\"\\#\\,\\#\\#0\";\r\n\tborder:.5pt solid windowtext;}\r\n-->\r\n</style>\r\n</head>\r\n\r\n<body link=\"#0563C1\" vlink=\"#954F72\">\r\n\r\n"
      "<table border=0 cellpadding=0 cellspacing=0 width=144 style='border-collapse:\r\n collapse;width:108pt'>\r\n<!--StartFragment-->\r\n <col width=72 span=2 style='width:54pt'>\r\n"
      " <tr height=22 style='height:16.5pt'>\r\n  <td height=22 class=xl65 width=72 style='height:16.5pt;width:54pt'>a</td>\r\n  <td class=xl65 align=right>1,200</td>\r\n </tr>\r\n<!--EndFragment-->\r\n</table>\r\n\r\n</body>\r\n\r\n</html>";
  for (const char* between : {"", "\r\n"}) same(cleaned(html, between), "<table border=\"0\" cellpadding=\"0\" cellspacing=\"0\" width=\"144\" style=\"border-collapse:   collapse;width:108pt\">\r\n <col width=\"72\" span=\"2\" style=\"width:54pt\">\r\n"
      " <tr height=\"22\" style=\"height:16.5pt\">\r\n  <td height=\"22\" class=\"xl65\" width=\"72\" style=\"height:16.5pt;width:54pt\">a</td>\r\n  <td class=\"xl65\" align=\"right\">1,200</td>\r\n </tr>\r\n</table>",
      "A spreadsheet's cells lost their table");
}
void shapes() {
  // What a version before this one passed on: rows whose table is gone for good.
  same(cleaned("<html><body><!--StartFragment--> <tr><td>a</td><td>b</td></tr><!--EndFragment--></body></html>"), "<table> <tr><td>a</td><td>b</td></tr></table>", "Rows without a table stayed without one");
  // Cells alone: their row comes along too.
  same(cleaned("<html><body><table border=1><tbody><tr height=20><td>before</td><!--StartFragment--><td>a</td><td>b</td><!--EndFragment--></tr></tbody></table></body></html>"),
      "<table border=\"1\"><tr height=\"20\"><td>a</td><td>b</td></tr></table>", "Cells lost their row or their table");
  same(cleaned("<html><body><!--StartFragment--><th>a</th><!--EndFragment--></body></html>"), "<table><tr><th>a</th></tr></table>", "A cell without anything around it stayed so");
  // Cells to the end of one row and the whole of the next.
  same(cleaned("<html><body><table><tr><!--StartFragment--><td>a</td></tr><tr><td>b</td></tr><!--EndFragment--></table></body></html>"), "<table><tr><td>a</td></tr><tr><td>b</td></tr></table>", "A row was ended twice");
  // The part of a table the first element is.
  for (const char* part : {"tbody", "thead", "tfoot"})
    same(cleaned(std::string("<html><body><table width=9><!--StartFragment--><") + part + "><tr><td>a</td></tr></" + part + "><!--EndFragment--></table></body></html>"),
        std::string("<table width=\"9\"><") + part + "><tr><td>a</td></tr></" + part + "></table>", "A part of a table lost it");
  // The innermost open table, not one around it and not one that has ended.
  same(cleaned("<html><body><table id=out><tr><td><table id=in><!--StartFragment--><tr><td>a</td></tr><!--EndFragment--></table></td></tr></table></body></html>"), "<table id=\"in\"><tr><td>a</td></tr></table>", "The wrong table came along");
  same(cleaned("<html><body><table id=over><tr><td>x</td></tr></table><!--StartFragment--><tr><td>a</td></tr><!--EndFragment--></body></html>"), "<table><tr><td>a</td></tr></table>", "A table that had ended came along");
  // The end mark behind the end of the table, and a table within a cell.
  same(cleaned("<html><body><table><!--StartFragment--><tr><td>a</td></tr></table><p>after</p><!--EndFragment--></body></html>"), "<table><tr><td>a</td></tr></table><p>after</p>", "The table was ended twice");
  same(cleaned("<html><body><table><!--StartFragment--><tr><td><table><tr><td>a</td></tr></table></td></tr><!--EndFragment--></table></body></html>"), "<table><tr><td><table><tr><td>a</td></tr></table></td></tr></table>", "A table within a cell was taken for the end");
}
void untouched() {
  // Words out of one cell are words, not a table; a whole table and everything else stays as it was.
  same(cleaned("<html><body><table><tr><td><!--StartFragment-->one <b>two</b><!--EndFragment--></td></tr></table></body></html>"), "one <b>two</b>", "Words of a cell became a table");
  same(cleaned("<html><body><table><tr><td><!--StartFragment--><b>two</b><!--EndFragment--></td></tr></table></body></html>"), "<b>two</b>", "Bold words of a cell became a table");
  same(cleaned("<html><body>\r\n<!--StartFragment-->\r\n<table border=1><tr><td>a</td></tr></table>\r\n<!--EndFragment--></body></html>"), "\r\n<table border=\"1\"><tr><td>a</td></tr></table>\r\n", "A whole table was changed");
  same(cleaned("<html><body><table><!--StartFragment-->text <tr><td>a</td></tr><!--EndFragment--></table></body></html>"), "text <tr><td>a</td></tr>", "A fragment that begins with words was changed");
  same(cleaned("<html><body><table><!--StartFragment--><!--EndFragment--></table></body></html>"), "", "An empty fragment got a table");
  same(cleaned("<html><body><!--StartFragment--></table></tr><!--EndFragment--></body></html>"), "</table></tr>", "End tags alone got a table");
}
void hostile() {
  // The table that comes along is cleaned like everything else.
  same(cleaned("<html><body><table border=1 background=\"\\\\evil\\a\" onmouseover=\"x()\" style=\"background:url(file://evil/a)\" width=\"9\"><!--StartFragment--><tr><td>a</td></tr><!--EndFragment--></table></body></html>"),
      "<table border=\"1\" width=\"9\"><tr><td>a</td></tr></table>", "The table brought what a fragment may not hold");
  same(cleaned("<html><body><!-- <table border=7> --><script>\"<table border=8>\"</script><!--StartFragment--><tr><td>a</td></tr><!--EndFragment--></body></html>"), "<table><tr><td>a</td></tr></table>", "A table in a comment or a script came along");
  same(cleaned("<html><body><table title=\"a > b < c\"><!--StartFragment--><tr><td>a &lt;b&gt; c</td></tr><!--EndFragment--></table></body></html>"), "<table title=\"a &gt; b &lt; c\"><tr><td>a &lt;b&gt; c</td></tr></table>", "An attribute's signs were read as tags");
}
}

int main(int argc, char** argv) {
  // clean <document with the marks> <out>: what is passed on of it, for a look at how a real browser pastes that.
  if (argc == 4 && std::string(argv[1]) == "clean") try {
    std::ifstream in(argv[2], std::ios::binary);
    const auto payload = clip::sanitizeHtmlFormat(copied(std::string(std::istreambuf_iterator<char>(in), {}))); const std::string text(payload.begin(), payload.end());
    std::ofstream out(argv[3], std::ios::binary); out << text.substr(offset(text, "StartHTML:")); return out ? 0 : 1;
  } catch (const std::exception& error) { std::cerr << error.what() << "\n"; return 1; }
  int failed = 0;
  for (const auto& [name, run] : std::vector<std::pair<const char*, std::function<void()>>>{{"excel", excel}, {"shapes", shapes}, {"untouched", untouched}, {"hostile", hostile}})
    try { run(); std::cout << name << " ok\n"; } catch (const std::exception& error) { ++failed; std::cerr << name << ": " << error.what() << "\n"; }
  if (failed) { std::cerr << failed << " failed\n"; return 1; }
  std::cout << "{\"kind\":\"clipboard-html\",\"checks\":" << checks << "}\n";
  return 0;
}

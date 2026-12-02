#!/usr/bin/env python3
#
#  Copyright (C) 2026 Team Kodi
#  This file is part of Kodi - https://kodi.tv
#
#  SPDX-License-Identifier: GPL-2.0-or-later
#  See LICENSES/README.md for more information.
#
"""Smoke tests for the static documentation site generator.

Generates the site into a temporary directory and checks the page
inventory, that every internal link resolves to an emitted file, and that
no href/src attribute uses an absolute path.
"""

import posixpath
import tempfile
import unittest
from html.parser import HTMLParser
from pathlib import Path

import generate_site
import kodi_schema
import markup


class LinkCollector(HTMLParser):

    def __init__(self):
        super().__init__()
        self.links = []

    def handle_starttag(self, tag, attrs):
        for key, value in attrs:
            if key in ("href", "src") and value is not None:
                self.links.append(value)


def is_external(link):
    return link.startswith(("http://", "https://", "mailto:"))


class TestSiteGeneration(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        cls.tempdir = tempfile.TemporaryDirectory()
        cls.out = Path(cls.tempdir.name) / "site"
        cls.written = generate_site.generate(cls.out)
        cls.vdir = "v" + kodi_schema.load_version().split(".")[0]
        cls.service = kodi_schema.load_service()

    @classmethod
    def tearDownClass(cls):
        cls.tempdir.cleanup()

    def html_names(self, folder):
        directory = self.out / self.vdir / folder
        return {path.name for path in directory.glob("*.html")}

    def test_method_page_count(self):
        names = self.html_names("methods")
        self.assertIn("index.html", names)
        self.assertEqual(len(names - {"index.html"}), len(self.service["methods"]))

    def test_notification_page_count(self):
        names = self.html_names("notifications")
        self.assertIn("index.html", names)
        self.assertEqual(
            len(names - {"index.html"}), len(self.service["notifications"]))

    def test_type_page_count(self):
        names = self.html_names("types")
        self.assertIn("index.html", names)
        self.assertEqual(len(names - {"index.html"}), len(self.service["types"]))

    def test_core_files_exist(self):
        for relative in ("index.html", "style.css", ".nojekyll",
                         f"{self.vdir}/errors.html",
                         f"{self.vdir}/openrpc.json",
                         f"{self.vdir}/asyncapi.json"):
            with self.subTest(relative=relative):
                self.assertTrue((self.out / relative).is_file())

    def test_internal_links_resolve_and_are_relative(self):
        pages = sorted(self.out.rglob("*.html"))
        self.assertTrue(pages)
        for page in pages:
            relative = page.relative_to(self.out).as_posix()
            collector = LinkCollector()
            collector.feed(page.read_text(encoding="utf-8"))
            for link in collector.links:
                if is_external(link):
                    continue
                with self.subTest(page=relative, link=link):
                    self.assertFalse(link.startswith("/"),
                                     "absolute path in href/src")
                    self.assertNotIn(":", link.split("/")[0].split("#")[0],
                                     "unexpected scheme or drive letter")
                    target, _, fragment = link.partition("#")
                    resolved = posixpath.normpath(
                        posixpath.join(posixpath.dirname(relative), target)) \
                        if target else relative
                    self.assertFalse(resolved.startswith(".."),
                                     "link escapes the site root")
                    self.assertTrue((self.out / resolved).is_file(),
                                    f"broken link to {resolved}")
                    if fragment:
                        self.assertIn(
                            f'id="{fragment}"',
                            (self.out / resolved).read_text(encoding="utf-8"),
                            f"no #{fragment} in {resolved}")

    def test_runtime_enum_pages_mention_introspect(self):
        service = kodi_schema.load_service()
        placeholders = [name for name, schema in service["types"].items()
                        if schema.get("x-kodi-runtime-enum")]
        self.assertGreater(len(placeholders), 0)
        for name in placeholders:
            with self.subTest(type=name):
                text = (self.out / self.vdir / "types"
                        / f"{name}.html").read_text(encoding="utf-8")
                self.assertIn("JSONRPC.Introspect", text)
                self.assertIn("runtime", text)

    def test_prose_documents_render_as_pages(self):
        for source, title in generate_site.PROSE_DOCUMENTS.items():
            page = self.out / self.vdir / (source[:-len(".md")] + ".html")
            with self.subTest(document=source):
                self.assertTrue(page.is_file())
                text = page.read_text(encoding="utf-8")
                self.assertIn(markup.esc(title), text)
                # nothing left unrendered
                self.assertNotIn("**", text)
                self.assertNotIn("``", text)

    def test_markdown_renders_the_forms_the_documents_use(self):
        rendered = markup.md_to_html(
            "# Title\n"
            "\n"
            "A paragraph with `code`, **bold** and [a link](x.html).\n"
            "\n"
            "- first item\n"
            "- second item\n"
            "\n"
            "| a | b |\n"
            "|---|---|\n"
            "| 1 | 2 |\n"
            "\n"
            "```json\n"
            "{\"k\": 1}\n"
            "```\n"
            "\n"
            "---\n")
        self.assertIn('<h1 id="title">Title</h1>', rendered)
        self.assertIn("<code>code</code>", rendered)
        self.assertIn("<strong>bold</strong>", rendered)
        self.assertIn('<a href="x.html">a link</a>', rendered)
        self.assertIn("<li>first item</li>", rendered)
        self.assertIn("<th>a</th>", rendered)
        self.assertIn("<td>1</td>", rendered)
        self.assertIn("<hr>", rendered)
        self.assertIn("&quot;k&quot;", rendered)
        # the alignment row of a table is not data
        self.assertNotIn("<td>---</td>", rendered)

    def test_markdown_headings_carry_the_ids_github_gives_them(self):
        rendered = markup.md_to_html(
            "## Renamed names\n"
            "## 2. Errors are more specific than `InvalidParams`\n"
            "## Renamed names\n")
        self.assertIn('<h2 id="renamed-names">', rendered)
        self.assertIn(
            '<h2 id="2-errors-are-more-specific-than-invalidparams">', rendered)
        self.assertIn('<h2 id="renamed-names-1">', rendered)

    def test_markdown_emphasis_can_wrap_a_code_span(self):
        rendered = markup.md_to_html("**`Thing.Method`** does a thing\n")
        self.assertIn("<strong><code>Thing.Method</code></strong>", rendered)
        self.assertNotIn("**", rendered)

    def test_markdown_leaves_markup_inside_code_alone(self):
        rendered = markup.md_to_html("Literal `**not bold**` here\n")
        self.assertIn("<code>**not bold**</code>", rendered)
        self.assertNotIn("<strong>", rendered)

    def test_landing_page_names_every_runtime_enum(self):
        text = (self.out / "index.html").read_text(encoding="utf-8")
        service = kodi_schema.load_service()
        placeholders = [name for name, schema in service["types"].items()
                        if schema.get("x-kodi-runtime-enum")]
        self.assertGreater(len(placeholders), 0)
        for name in placeholders:
            with self.subTest(type=name):
                self.assertIn(f"<code>{markup.esc(name)}</code>", text)

    def test_landing_page_renders_every_example(self):
        text = (self.out / "index.html").read_text(encoding="utf-8")
        examples = generate_site.load_examples()
        self.assertTrue(examples)
        curl_count = text.count("curl -X POST http://localhost:8080/jsonrpc")
        for (_, name), example in examples.items():
            with self.subTest(example=name):
                self.assertIn(markup.esc(example["title"]), text)
        self.assertEqual(curl_count, sum(kind == "method" for kind, _ in examples))

    def test_errors_page_lists_whole_taxonomy(self):
        text = (self.out / self.vdir
                / "errors.html").read_text(encoding="utf-8")
        for error in kodi_schema.load_error_taxonomy():
            with self.subTest(error=error["name"]):
                self.assertIn(f"<code>{error['code']}</code>", text)
                self.assertIn(markup.esc(error["name"]), text)

    def test_method_pages_list_their_declared_errors(self):
        for name, method in self.service["methods"].items():
            page = (self.out / self.vdir / "methods"
                    / f"{name}.html").read_text(encoding="utf-8")
            with self.subTest(method=name):
                for error in method["errors"]:
                    self.assertIn(f'href="../errors.html#{error}"', page)
                if not method["errors"]:
                    self.assertNotIn('href="../errors.html#', page)

    def test_method_pages_list_their_declared_reasons(self):
        for name, method in self.service["methods"].items():
            page = (self.out / self.vdir / "methods"
                    / f"{name}.html").read_text(encoding="utf-8")
            with self.subTest(method=name):
                for reasons in method["reasons"].values():
                    for reason in reasons:
                        self.assertIn(f'href="../errors.html#{reason}"', page)

    def test_errors_page_lists_every_reason(self):
        text = (self.out / self.vdir
                / "errors.html").read_text(encoding="utf-8")
        for reason in kodi_schema.load_reason_taxonomy():
            with self.subTest(reason=reason["name"]):
                self.assertIn(f'id="{reason["name"]}"', text)


class TestExamples(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        cls.service = kodi_schema.load_service()
        cls.examples = generate_site.load_examples()

    def test_examples_exist(self):
        self.assertTrue(self.examples)

    def test_method_examples(self):
        methods = self.service["methods"]
        for (kind, name), example in self.examples.items():
            if kind != "method":
                continue
            with self.subTest(method=name):
                self.assertIn(name, methods)
                self.assertEqual(example["request"]["method"], name)
                self.assertEqual(example["request"]["jsonrpc"], "2.0")
                self.assertEqual(example["response"]["jsonrpc"], "2.0")
                self.assertEqual(example["request"]["id"],
                                 example["response"]["id"])
                declared = {descriptor["name"] for descriptor
                            in methods[name].get("params", [])}
                given = set(example["request"].get("params", {}))
                self.assertLessEqual(given, declared)

    def test_notification_examples(self):
        notifications = self.service["notifications"]
        for (kind, name), example in self.examples.items():
            if kind != "notification":
                continue
            with self.subTest(notification=name):
                self.assertIn(name, notifications)
                message = example["message"]
                self.assertEqual(message["jsonrpc"], "2.0")
                self.assertEqual(message["method"], name)
                declared = {descriptor["name"] for descriptor
                            in notifications[name].get("params", [])}
                self.assertLessEqual(set(message["params"]), declared)


class TestMarkup(unittest.TestCase):

    def test_inline_forms(self):
        rendered = markup.md_inline("a *b* **c** `*d*` [e](f) 2*3*4")
        self.assertEqual(rendered, 'a <em>b</em> <strong>c</strong> <code>*d*</code> '
                                   '<a href="f">e</a> 2*3*4')

    def test_a_fence_indented_under_a_list_item_is_a_code_block(self):
        rendered = markup.md_to_html(
            "- an item:\n"
            "\n"
            "  ```json\n"
            "  {\"k\": [\n"
            "    1]}\n"
            "  ```\n"
            "- next item\n")
        self.assertIn("<pre><code>{&quot;k&quot;: [\n  1]}</code></pre>",
                      rendered)
        self.assertIn("<li>next item</li>", rendered)
        self.assertNotIn("``", rendered)

if __name__ == "__main__":
    unittest.main()

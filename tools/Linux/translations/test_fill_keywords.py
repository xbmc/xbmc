import unittest
import xml.etree.ElementTree as ET

from fill_keywords import fill_keywords


class TestKeywords(unittest.TestCase):
    def test_partial_translations(self):
        keywords = ET.fromstring("""
            <keywords>
                <keyword translate="no">xbmc</keyword>
                <keyword>media center</keyword>
                <keyword xml:lang="de">Medienzentrum</keyword>
                <keyword xml:lang="fr">centre multimédia</keyword>
                <keyword>music</keyword>
                <keyword xml:lang="fr">musique</keyword>
                <keyword>tv</keyword>
            </keywords>
        """)
        fill_keywords(keywords)

        for locale, expected in {
            "de": ["xbmc", "Medienzentrum", "music", "tv"],
            "fr": ["xbmc", "centre multimédia", "musique", "tv"],
        }.items():
            nodes = keywords.findall(f"keyword[@xml:lang='{locale}']",
                                     {"xml": "http://www.w3.org/XML/1998/namespace"})
            self.assertCountEqual([node.text for node in nodes], expected)

import sys
import xml.etree.ElementTree as ET


def fill_keywords(keywords):
    lang = "{http://www.w3.org/XML/1998/namespace}lang"
    translations = {}
    localized = {}
    # msgfmt places each translation immediately after its source keyword.
    for keyword in keywords.findall("keyword"):
        locale = keyword.get(lang)
        if locale is None:
            source = keyword.text
            translations[source] = set()
        else:
            translations[source].add(locale)
            localized.setdefault(locale, set()).add(keyword.text)

    for locale, terms in localized.items():
        for source, languages in translations.items():
            if locale not in languages and source not in terms:
                ET.SubElement(keywords, "keyword", {lang: locale}).text = source


if __name__ == "__main__":
    tree = ET.parse(sys.stdin.buffer)
    fill_keywords(tree.find("keywords"))
    tree.write(sys.stdout.buffer, encoding="utf-8", xml_declaration=True)

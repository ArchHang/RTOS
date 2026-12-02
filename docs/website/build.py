"""Render the RTOS developer handbook as a portable static site."""

import argparse
from dataclasses import dataclass
from html import escape, unescape
from html.parser import HTMLParser
import json
from pathlib import Path, PurePosixPath
import posixpath
import re
from string import Template
from urllib.parse import quote, unquote, urlsplit, urlunsplit
from xml.etree.ElementTree import Element

from markdown import Markdown
from markdown.extensions import Extension
from markdown.extensions.toc import TocExtension, slugify_unicode
from markdown.treeprocessors import Treeprocessor


SITE = Path(__file__).resolve().parent
REPO = SITE.parents[1]
GITHUB = "https://github.com/ArchHang/RTOS"
GROUPS = ("入门", "开发指南", "API 参考")
PUBLIC_SCHEMES = {"https", "http", "mailto"}
SINGLE_FILE = "RTOS-developer-handbook.html"


@dataclass(frozen=True)
class Page:
    route: str
    source: str
    label: str
    section: str
    description: str

    @property
    def kind(self):
        if self.route == "index.html":
            return "home"
        return "contract" if self.route.startswith("api/") else "guide"


PAGES = (
    Page("index.html", "", "开发者首页", "入门",
         "面向 MCU 的 RTOS 中文开发手册、集成指南与 API 参考。"),
    Page("guides/overview.html", "docs/developer/README.md", "手册概览", "入门",
         "阅读路径、工程层次和应用开发约定。"),
    Page("guides/integration.html", "docs/developer/integration.md", "快速开始", "入门",
         "工程集成、首个任务、Cortex-M 移植与配置。"),
    Page("guides/workflow.html", "docs/developer/workflow.md", "业务实战", "入门",
         "从传感器中断到任务、共享快照和可观测故障。"),
    Page("guides/kernel.html", "docs/developer/kernel.md", "内核与移植", "开发指南",
         "调度、任务、定时器、性能统计和 Cortex-M 异常上下文。"),
    Page("guides/ipc-memory.html", "docs/developer/ipc-memory.md", "IPC 与内存", "开发指南",
         "队列、信号量、互斥锁、事件组与固定块池和通用堆。"),
    Page("guides/usb.html", "docs/developer/usb.md", "USB 设备与适配", "开发指南",
         "CherryUSB 集成、CDC ACM、HID、MSC 及设备会话。"),
    Page("guides/engineering.html", "docs/developer/engineering.md", "编码与排障", "开发指南",
         "编码约定、任务和 ISR 设计、关闭顺序与故障诊断。"),
    Page("guides/api-reference.html", "docs/developer/api-reference.md", "API 索引", "API 参考",
         "按公共头文件浏览入口、回调与逐项契约。"),
    Page("api/kernel.html", "docs/ai/contracts_kernel.md", "内核与移植契约", "API 参考",
         "内核入口、任务、调度与处理器端口的接口约束。"),
    Page("api/ipc-memory.html", "docs/ai/contracts_ipc_memory.md", "IPC 与内存契约", "API 参考",
         "IPC 对象和内存分配接口的调用契约。"),
    Page("api/services-usb.html", "docs/ai/contracts_services_usb.md", "服务与 USB 契约", "API 参考",
         "定时器、性能观察、USB OSAL 和 USB 设备接口的调用契约。"),
)
PAGE_ROUTES = {page.route: page for page in PAGES}
SOURCE_ROUTES = {page.source: page.route for page in PAGES if page.source}


def read(path):
    return path.read_text(encoding="utf-8-sig")


def page_relative(current_route, target_route):
    return posixpath.relpath(target_route, posixpath.dirname(current_route) or ".")


def section_url(route, fragment):
    return f"{route}#{quote(fragment)}" if fragment else route


def resolve_link(href, page):
    address = urlsplit(href)
    if address.scheme in PUBLIC_SCHEMES or (address.netloc and not address.scheme):
        return href
    if address.scheme:
        raise ValueError(f"Unsupported link scheme in {page.source}: {href}")
    if not address.path:
        return href

    linked = (REPO / page.source).parent / unquote(address.path)
    linked = linked.resolve()
    if not linked.is_relative_to(REPO) or not linked.exists():
        raise ValueError(f"Unresolved source link in {page.source}: {href}")

    name = linked.relative_to(REPO).as_posix()
    route = SOURCE_ROUTES.get(name)
    if route:
        path = page_relative(page.route, route)
    else:
        ref = "tree" if linked.is_dir() else "blob"
        path = f"{GITHUB}/{ref}/main/{quote(name)}"
    return urlunsplit(("", "", path, address.query, address.fragment))


class SiteMarkup(Treeprocessor):
    """Resolve Markdown links and wrap tables before HTML serialization."""

    def __init__(self, md, page):
        super().__init__(md)
        self.page = page

    def run(self, root):
        for link in root.iter("a"):
            if "href" in link.attrib:
                link.set("href", resolve_link(link.get("href"), self.page))
        for parent in list(root.iter()):
            for index, child in enumerate(list(parent)):
                if child.tag == "table":
                    wrapper = Element("div", {
                        "class": "table-scroll",
                        "tabindex": "0",
                        "role": "region",
                        "aria-label": "可横向滚动的表格",
                    })
                    parent.remove(child)
                    wrapper.append(child)
                    parent.insert(index, wrapper)


class SiteMarkupExtension(Extension):
    def __init__(self, page):
        super().__init__()
        self.page = page

    def extendMarkdown(self, md):
        # Run after the built-in inline parser, when href attributes exist.
        md.treeprocessors.register(SiteMarkup(md, self.page), "site_markup", 5)


def flatten_headings(headings):
    for heading in headings:
        yield heading
        yield from flatten_headings(heading["children"])


def render_wait_flowchart(match):
    """Render the handbook's labelled wait graph and retain its Mermaid source."""
    lines = unescape(match[1]).strip().splitlines()
    if not lines or lines[0] != "flowchart LR":
        return match[0]

    labels = {}
    branches = {}
    for line in lines[1:]:
        left, arrow, right = line.strip().partition(" -->")
        condition = ""
        right = right.strip()
        if not arrow:
            return match[0]
        if right.startswith("|"):
            condition, delimiter, right = right[1:].partition("|")
            if not delimiter:
                return match[0]

        pair = []
        for expression in (left, right):
            node = re.fullmatch(r"([A-Za-z_]\w*)(?:\[([^\]]+)\]|\{([^}]+)\})?",
                                expression.strip())
            if not node:
                return match[0]
            key, step, decision = node.groups()
            branches.setdefault(key, [])
            if step or decision:
                labels[key] = step or decision
            pair.append(key)
        source, target = pair
        branches[source].append((condition, target))

    if set(branches) != set(labels):
        return match[0]
    nodes = []
    for key, outgoing in branches.items():
        options = []
        for condition, target in outgoing:
            label = (
                f'<span class="flow-condition">{escape(condition)}</span> '
                if condition else ""
            )
            options.append(
                f'<li>{label}<a href="#wait-{target}">{escape(labels[target])}</a></li>'
            )
        items = '<ul class="flow-branches">' + "".join(options) + "</ul>" if options else ""
        nodes.append(
            f'<li class="flow-node" id="wait-{key}"><strong>{escape(labels[key])}</strong>'
            f'{items}</li>'
        )

    return (
        '<figure class="flow-diagram">'
        '<figcaption>等待与唤醒流程</figcaption>'
        '<ol class="flow-steps">' + "\n".join(nodes) + "</ol>"
        '<details class="flow-source"><summary>Mermaid 图源</summary>'
        + match[0] + "</details></figure>"
    )


def render_article(page):
    markdown = Markdown(extensions=[
        "fenced_code",
        "tables",
        TocExtension(slugify=slugify_unicode),
        SiteMarkupExtension(page),
    ])
    source = read(REPO / page.source)
    body = markdown.convert(source)
    if page.route == "guides/ipc-memory.html":
        body = re.sub(r'<pre><code class="language-mermaid">(.*?)</code></pre>',
                      render_wait_flowchart, body, count=1, flags=re.S)
    headings = list(flatten_headings(markdown.toc_tokens))
    title = next(heading["name"] for heading in headings if heading["level"] == 1)
    return title, body, headings


def make_toc(page, headings):
    # Contract pages link to their categories; individual symbols are in API search.
    max_level = 2 if page.kind == "contract" else 3
    links = [
        f'<li class="toc-level-{heading["level"]}">'
        f'<a href="#{quote(heading["id"])}">{escape(heading["name"])}</a></li>'
        for heading in headings
        if 2 <= heading["level"] <= max_level
    ]
    return '<ul class="toc-list">' + "\n".join(links) + "</ul>" if links else ""


def make_navigation(page=None):
    groups = []
    for group in GROUPS:
        links = []
        for item in PAGES:
            if item.section != group:
                continue
            current = ' aria-current="page"' if item == page else ""
            route = page_relative(page.route if page else "index.html", item.route)
            links.append(
                f'<li><a class="nav-link" href="{route}"{current}>{escape(item.label)}</a></li>'
            )
        groups.append(
            f'<div class="nav-group"><p class="nav-group-label">{escape(group)}</p>'
            f'<ul>{"".join(links)}</ul></div>'
        )
    return "\n".join(groups)


def make_breadcrumbs(page):
    if page.kind == "home":
        return ""
    home = page_relative(page.route, "index.html")
    return (
        f'<a href="{home}">开发手册</a><span aria-hidden="true">/</span>'
        f'<span>{escape(page.section)}</span><span aria-hidden="true">/</span>'
        f'<span aria-current="page">{escape(page.label)}</span>'
    )


def make_search_symbols():
    entries = json.loads(read(REPO / "docs/ai/api_index.json"))["entries"]
    symbols = []
    for entry in entries:
        page = PAGE_ROUTES[SOURCE_ROUTES[entry["document"]]]
        detail = entry.get("signature") or entry["header"]
        symbols.append({
            "title": entry["name"],
            "url": section_url(page.route, entry["anchor"]),
            "section": page.label,
            "detail": " ".join(detail.split()),
            "keywords": " ".join(filter(None, (
                entry.get("classification"), entry.get("header"), entry.get("implementation"),
            ))),
        })
    return symbols


def make_search_headings(page, title, headings):
    results = [{
        "title": title,
        "url": page.route,
        "section": page.section,
        "detail": page.description,
    }]
    max_level = 2 if page.kind == "contract" else 3
    for heading in headings:
        if 2 <= heading["level"] <= max_level:
            results.append({
                "title": heading["name"],
                "url": section_url(page.route, heading["id"]),
                "section": page.label,
                "detail": title,
            })
    return results


def single_id(route, fragment=""):
    page_id = "page-" + posixpath.splitext(route)[0].replace("/", "-")
    return f"{page_id}--{fragment}" if fragment else page_id


def single_link(route, href):
    address = urlsplit(href)
    if address.scheme or address.netloc:
        return href
    target = posixpath.normpath(posixpath.join(posixpath.dirname(route), unquote(address.path)))
    if not address.path:
        target = route
    if target not in PAGE_ROUTES or address.query:
        raise ValueError(f"{route}: cannot bundle link {href}")
    return "#" + quote(single_id(target, unquote(address.fragment)))


class SingleMarkup(HTMLParser):
    """Give each article its own ID namespace while preserving native fragment links."""

    def __init__(self, route):
        super().__init__(convert_charrefs=False)
        self.route = route
        self.parts = []

    def start(self, tag, attrs, ending):
        attributes = []
        for name, value in attrs:
            if value is None:
                attributes.append(name)
                continue
            if name == "id":
                value = single_id(self.route, value)
            elif name == "href":
                value = single_link(self.route, value)
            elif name in {"aria-labelledby", "aria-describedby", "aria-controls", "for"}:
                value = " ".join(single_id(self.route, part) for part in value.split())
            attributes.append(f'{name}="{escape(value, quote=True)}"')
        self.parts.append("<" + " ".join([tag, *attributes]) + ending)

    def handle_starttag(self, tag, attrs):
        self.start(tag, attrs, ">")

    def handle_startendtag(self, tag, attrs):
        self.start(tag, attrs, " />")

    def handle_endtag(self, tag):
        self.parts.append(f"</{tag}>")

    def handle_data(self, data):
        self.parts.append(data)

    def handle_entityref(self, name):
        self.parts.append(f"&{name};")

    def handle_charref(self, name):
        self.parts.append(f"&#{name};")

    def handle_comment(self, data):
        self.parts.append(f"<!--{data}-->")


def single_markup(route, text):
    parser = SingleMarkup(route)
    parser.feed(text)
    parser.close()
    return "".join(parser.parts)


def search_script(entries):
    encoded = json.dumps(entries, ensure_ascii=False, separators=(",", ":"))
    return "window.RTOS_SEARCH_INDEX = " + encoded.replace("<", "\\u003c") + ";\n"


def render_site(single_file=False):
    layout = Template(read(SITE / "layout.html"))
    article = Template(read(SITE / "article.html"))
    output = {}
    sections = []
    symbols = make_search_symbols()
    headings_index = []

    for page in PAGES:
        if page.kind == "home":
            title, body, headings = "RTOS 开发手册", read(SITE / "home.html"), []
        else:
            title, body, headings = render_article(page)
        toc = make_toc(page, headings)
        if toc:
            inline_toc = f'<details class="article-toc"><summary>本页目录</summary>{toc}</details>'
            body = body.replace("</h1>", f"</h1>\n{inline_toc}", 1)
        headings_index.extend(make_search_headings(page, title, headings))
        root = "" if page.kind == "home" else "../"
        articles = article.substitute(
            title=escape(title), root=root, breadcrumbs=make_breadcrumbs(page), body=body, toc=toc,
        )
        if single_file:
            markup = single_markup(page.route, articles)
            sections.append(
                f'<section id="{single_id(page.route)}" class="handbook-section" '
                f'data-page="{page.kind}" aria-label="{escape(title)}">\n{markup}</section>'
            )
            continue
        resources = (
            f'<link rel="stylesheet" href="{root}handbook.css">\n'
            f'    <script defer src="{root}search-data.js"></script>\n'
            f'    <script defer src="{root}handbook.js"></script>'
        )
        output[page.route] = layout.substitute(
            title=escape(title),
            description=escape(page.description),
            root=root,
            home_link=root + "index.html",
            navigation=make_navigation(page),
            articles=articles,
            page_type=page.kind,
            head_resources=resources,
            body_resources="",
        ).encode("utf-8")

    if single_file:
        symbols, headings_index = (
            [{**entry, "url": single_link("index.html", entry["url"])} for entry in entries]
            for entries in (symbols, headings_index)
        )
        stylesheet = read(SITE / "handbook.css")
        script = read(SITE / "handbook.js")
        if re.search(r"url\s*\(|@import\b|</style", stylesheet, re.I) or "</script" in script.lower():
            raise ValueError("Single-file CSS and JS must be safe to embed without other resources")
        fallback = (
            '<noscript><style>#theme-toggle,#search-trigger,#menu-toggle{display:none}'
            '@media(max-width:51rem){#site-navigation{display:block;position:static;'
            'height:auto;width:auto;border-right:0;border-bottom:1px solid var(--line)}}'
            '</style></noscript>'
        )
        output[SINGLE_FILE] = layout.substitute(
            title="RTOS 开发手册",
            description=escape(PAGES[0].description),
            root="",
            home_link=single_link("index.html", "index.html"),
            navigation=single_markup("index.html", make_navigation()),
            articles="\n".join(sections),
            page_type="single",
            head_resources=f"<style>\n{stylesheet}</style>\n{fallback}",
            body_resources=f"<script>\n{search_script(symbols + headings_index)}{script}</script>",
        ).encode("utf-8")
        return output, symbols, headings_index

    output["search-data.js"] = search_script(symbols + headings_index).encode("utf-8")
    for name in ("handbook.css", "handbook.js"):
        output[name] = (SITE / name).read_bytes()
    for asset in sorted((SITE / "assets").rglob("*")):
        if asset.is_file():
            output[asset.relative_to(SITE).as_posix()] = asset.read_bytes()
    return output, symbols, headings_index


class PageLinks(HTMLParser):
    def __init__(self):
        super().__init__()
        self.anchors = set()
        self.duplicate_ids = []
        self.urls = []
        self.resource_urls = []

    def handle_starttag(self, tag, attrs):
        values = dict(attrs)
        element_id = values.get("id")
        if element_id:
            if element_id in self.anchors:
                self.duplicate_ids.append(element_id)
            self.anchors.add(element_id)
        attribute = {"a": "href", "link": "href", "img": "src", "script": "src"}.get(tag)
        if attribute and values.get(attribute):
            self.urls.append(values[attribute])
        if tag != "a":
            self.resource_urls.extend(values[name] for name in ("src", "srcset", "poster")
                                      if values.get(name))
            if tag in {"link", "use", "image"} and values.get("href"):
                self.resource_urls.append(values["href"])


def check_links(output, search, entry_page="index.html"):
    pages = {}
    failures = []
    for route, source in output.items():
        if not route.endswith(".html"):
            continue
        index = PageLinks()
        index.feed(source.decode("utf-8"))
        for duplicate in index.duplicate_ids:
            failures.append(f"{route}: multiple elements use '#{duplicate}'")
        if route == SINGLE_FILE and index.resource_urls:
            failures.append(f"{route}: resource URLs cannot be loaded by the single-file manual")
        pages[route] = index

    links = [(route, url) for route, page in pages.items() for url in page.urls]
    links.extend((entry_page, entry["url"]) for entry in search)
    local_count = 0
    for route, url in links:
        address = urlsplit(url)
        if address.scheme in PUBLIC_SCHEMES or (address.netloc and not address.scheme):
            continue
        if address.scheme:
            failures.append(f"{route}: unsupported generated link {url}")
            continue
        name = unquote(address.path)
        if name.startswith("/"):
            failures.append(f"{route}: absolute local link cannot be opened from a file: {url}")
            continue
        target = posixpath.normpath(posixpath.join(posixpath.dirname(route), name)) if name else route
        if target not in output:
            failures.append(f"{route}: file not generated for {url}")
        elif address.fragment and target in pages and unquote(address.fragment) not in pages[target].anchors:
            failures.append(f"{route}: anchor not found for {url}")
        local_count += 1

    if failures:
        problems = "\n".join(dict.fromkeys(failures))
        raise ValueError(f"Generated handbook has invalid links or IDs:\n{problems}")
    return len(pages), local_count


def sync_output(destination, output, check_only):
    if check_only:
        stale = [
            name for name, content in output.items()
            if not (destination / name).is_file() or (destination / name).read_bytes() != content
        ]
        if stale:
            raise ValueError("Generated files are missing or out of date: " + ", ".join(stale))
        unexpected = sorted(
            path.relative_to(destination).as_posix()
            for path in destination.rglob("*")
            if path.is_file() and path.relative_to(destination).as_posix() not in output
        )
        if unexpected:
            raise ValueError("Generated directory contains extra files: " + ", ".join(unexpected))
        return
    for name, content in output.items():
        target = destination / Path(PurePosixPath(name))
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(content)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--single-file", action="store_true", help="bundle the whole manual as one HTML")
    parser.add_argument("--output", type=Path,
                        help="output directory for the website, or output HTML with --single-file")
    parser.add_argument("--check", action="store_true", help="verify output without writing files")
    args = parser.parse_args()
    output, symbols, headings = render_site(args.single_file)
    if args.single_file:
        destination = args.output or SITE / SINGLE_FILE
        content = output[SINGLE_FILE]
        _, link_count = check_links(output, symbols + headings, SINGLE_FILE)
        if args.check:
            if not destination.is_file() or destination.read_bytes() != content:
                raise ValueError(f"Single-file manual is missing or out of date: {destination}")
        else:
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(content)
        print(f"1 HTML file, {len(PAGES)} chapters, {len(symbols)} API symbols, "
              f"{link_count} internal link checks.")
        print(destination.resolve())
        return
    destination = args.output or SITE / "dist"
    page_count, link_count = check_links(output, symbols + headings)
    sync_output(destination, output, args.check)
    print(f"{page_count} HTML pages, {len(symbols)} API symbols, {len(headings)} headings/pages, "
          f"{link_count} internal link checks.")
    if not args.check:
        print((destination / "index.html").resolve())


if __name__ == "__main__":
    main()

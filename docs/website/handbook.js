(() => {
  "use strict";

  const themeKey = "archhang-rtos-handbook-theme";
  const resultLimit = 12;
  const singleFile = document.body.dataset.page === "single";
  const pageRoot = singleFile ? null : new URL(document.body.dataset.root || "./", location.href);

  function setupSingleFile() {
    if (!singleFile) {
      return;
    }
    const pages = document.querySelectorAll(".handbook-section");
    const links = document.querySelectorAll("#site-navigation .nav-link");
    let current = null;

    function showFragment() {
      let target = null;
      try {
        target = document.getElementById(decodeURIComponent(location.hash.slice(1)));
      } catch {
        // An invalid fragment is treated like a link to the cover.
      }
      const section = target?.closest(".handbook-section");
      if (target && !section && current) {
        return; // Keep the chapter visible when using the global skip link.
      }
      current = section ?? pages[0];
      for (const page of pages) {
        page.hidden = page !== current;
      }
      for (const link of links) {
        if (link.getAttribute("href") === "#" + current.id) {
          link.setAttribute("aria-current", "page");
        } else {
          link.removeAttribute("aria-current");
        }
      }
      document.title = current.getAttribute("aria-label");
      (section ? target : current).scrollIntoView();
    }

    showFragment();
    window.addEventListener("hashchange", showFragment);
  }

  function setupTheme() {
    const toggle = document.getElementById("theme-toggle");
    const preference = window.matchMedia("(prefers-color-scheme: dark)");
    let choice = null;

    try {
      const saved = window.localStorage.getItem(themeKey);
      if (saved === "dark" || saved === "light") {
        choice = saved;
      }
    } catch {
      // A local file or a privacy setting may block persistent storage.
    }

    function showTheme(theme) {
      document.documentElement.dataset.theme = theme;
      if (toggle) {
        toggle.setAttribute("aria-pressed", String(theme === "dark"));
        toggle.title = theme === "dark" ? "切换为浅色主题" : "切换为深色主题";
      }
    }

    showTheme(choice || (preference.matches ? "dark" : "light"));
    preference.addEventListener("change", (event) => {
      if (!choice) {
        showTheme(event.matches ? "dark" : "light");
      }
    });
    toggle?.addEventListener("click", () => {
      choice = document.documentElement.dataset.theme === "dark" ? "light" : "dark";
      showTheme(choice);
      try {
        window.localStorage.setItem(themeKey, choice);
      } catch {
        // The visible choice still applies for this page.
      }
    });
  }

  function setupMenu() {
    const toggle = document.getElementById("menu-toggle");
    const navigation = document.getElementById("site-navigation");
    const backdrop = document.querySelector(".mobile-backdrop");
    const narrow = window.matchMedia("(max-width: 51rem)");
    if (!toggle || !navigation) {
      return;
    }

    function setOpen(open) {
      document.body.classList.toggle("menu-open", open);
      toggle.setAttribute("aria-expanded", String(open));
      toggle.setAttribute("aria-label", open ? "关闭章节导航" : "展开章节导航");
    }

    toggle.addEventListener("click", () => setOpen(toggle.getAttribute("aria-expanded") !== "true"));
    narrow.addEventListener("change", (event) => {
      if (!event.matches) {
        setOpen(false);
      }
    });
    backdrop?.addEventListener("click", () => {
      setOpen(false);
      toggle.focus();
    });
    navigation.addEventListener("click", (event) => {
      if (event.target.closest("a")) {
        setOpen(false);
      }
    });
    document.addEventListener("click", (event) => {
      if (!toggle.contains(event.target) && !navigation.contains(event.target)) {
        setOpen(false);
      }
    });
    document.addEventListener("keydown", (event) => {
      if (!event.defaultPrevented && event.key === "Escape"
          && document.body.classList.contains("menu-open")
          && !document.querySelector("dialog[open]")) {
        event.preventDefault();
        setOpen(false);
        toggle.focus();
      }
    });
  }

  function normalize(text) {
    return String(text ?? "").normalize("NFKC").toLowerCase().trim();
  }

  function readSearchEntries() {
    const index = Array.isArray(window.RTOS_SEARCH_INDEX) ? window.RTOS_SEARCH_INDEX : [];
    const entries = [];

    for (const item of index) {
      if (typeof item?.url !== "string" || typeof item.title !== "string") {
        continue;
      }
      let url = item.url;
      if (pageRoot) {
        try {
          url = new URL(url, pageRoot).href;
        } catch {
          continue;
        }
        if (!url.startsWith(pageRoot.href)) {
          continue;
        }
      } else if (!url.startsWith("#")) {
        continue;
      }
      entries.push({
        title: item.title,
        section: item.section,
        detail: item.detail,
        url,
        titleKey: normalize(item.title),
        keywords: normalize([item.section, item.detail, item.keywords].join(" ")),
      });
    }

    return entries;
  }

  function rankEntry(entry, query, terms) {
    if (entry.titleKey === query) {
      return 400;
    }
    if (entry.titleKey.startsWith(query)) {
      return 300;
    }
    if (entry.titleKey.includes(query)) {
      return 200;
    }
    if (terms.every((term) => entry.titleKey.includes(term) || entry.keywords.includes(term))) {
      return 1 + terms.filter((term) => entry.titleKey.includes(term)).length;
    }
    return 0;
  }

  function createResult(entry) {
    const row = document.createElement("li");
    row.className = "search-result";
    const link = document.createElement("a");
    link.className = "search-result-link";
    link.href = entry.url;

    for (const [field, value] of Object.entries({
      title: entry.title,
      section: entry.section,
      detail: entry.detail,
    })) {
      if (value) {
        const part = document.createElement("span");
        part.className = `search-result-${field}`;
        part.textContent = value;
        link.append(part);
      }
    }

    row.append(link);
    return row;
  }

  function setupSearch() {
    const trigger = document.getElementById("search-trigger");
    const dialog = document.getElementById("search-dialog");
    const close = document.getElementById("search-close");
    const field = document.getElementById("handbook-search");
    const results = document.getElementById("search-results");
    const status = document.getElementById("search-status");
    if (!trigger || !dialog || !close || !field || !results || !status) {
      return;
    }
    const entries = readSearchEntries();
    let returnFocus = trigger;

    function renderResults() {
      const query = normalize(field.value).replace(/\s+/g, " ");
      results.replaceChildren();
      if (!query) {
        status.textContent = "输入 API 名称、头文件或主题关键词。";
        return;
      }

      const terms = query.split(" ");
      const matches = entries
        .map((entry) => ({ entry, score: rankEntry(entry, query, terms) }))
        .filter(({ score }) => score > 0)
        .sort((first, second) => second.score - first.score);
      if (matches.length === 0) {
        status.textContent = "没有匹配项。";
        return;
      }
      status.textContent = matches.length > resultLimit
        ? `找到 ${matches.length} 项，显示前 ${resultLimit} 项。`
        : `找到 ${matches.length} 项。`;
      results.append(...matches.slice(0, resultLimit).map(({ entry }) => createResult(entry)));
    }

    function openSearch() {
      if (!dialog.open) {
        const focused = document.activeElement;
        returnFocus = focused instanceof HTMLElement && focused !== document.body ? focused : trigger;
        dialog.showModal();
      }
      renderResults();
      field.focus();
      field.select();
    }

    trigger.addEventListener("click", openSearch);
    close.addEventListener("click", () => dialog.close());
    dialog.addEventListener("close", () => {
      returnFocus.focus({ preventScroll: true });
    });
    field.addEventListener("input", renderResults);
    results.addEventListener("click", (event) => {
      const link = event.target.closest("a");
      if (link && !event.ctrlKey && !event.metaKey && !event.shiftKey && !event.altKey) {
        dialog.close();
      }
    });
    dialog.addEventListener("keydown", (event) => {
      if (event.isComposing) {
        return;
      }
      const links = Array.from(results.querySelectorAll("a"));
      if (links.length === 0) {
        return;
      }
      if (event.target === field && event.key === "Enter") {
        event.preventDefault();
        links[0].click();
        return;
      }
      if (event.key !== "ArrowDown" && event.key !== "ArrowUp") {
        return;
      }
      const index = links.indexOf(event.target);
      if (index === -1 && event.target !== field) {
        return;
      }
      const next = index + (event.key === "ArrowDown" ? 1 : -1);
      event.preventDefault();
      if (next < 0) {
        (index === -1 ? links[links.length - 1] : field).focus();
      } else if (next < links.length) {
        links[next].focus();
      }
    });
    document.addEventListener("keydown", (event) => {
      const editable = event.target instanceof Element
        && event.target.closest("input, textarea, select, [contenteditable]:not([contenteditable='false'])");
      const command = (event.ctrlKey || event.metaKey) && !event.altKey
        && event.key.toLowerCase() === "k";
      const slash = event.key === "/" && !editable && !event.ctrlKey && !event.metaKey && !event.altKey;
      if (!event.defaultPrevented && !event.isComposing && (command || slash)) {
        event.preventDefault();
        openSearch();
      }
    });
  }

  async function copyText(text) {
    if (navigator.clipboard?.writeText) {
      try {
        await navigator.clipboard.writeText(text);
        return true;
      } catch {
        // Fall back for local files and browsers with restricted clipboard access.
      }
    }

    const focused = document.activeElement;
    const helper = document.createElement("textarea");
    helper.value = text;
    helper.setAttribute("readonly", "");
    helper.style.cssText = "position:fixed;inset:0 auto auto -9999px;opacity:0";
    document.body.append(helper);
    helper.select();
    try {
      return document.execCommand("copy");
    } catch {
      return false;
    } finally {
      helper.remove();
      focused?.focus({ preventScroll: true });
    }
  }

  function setupCodeCopy() {
    for (const code of document.querySelectorAll(".article-body pre > code")) {
      const pre = code.parentElement;
      const wrapper = document.createElement("div");
      wrapper.className = "code-block";
      const button = document.createElement("button");
      button.className = "code-copy";
      button.type = "button";
      button.textContent = "复制代码";
      pre.replaceWith(wrapper);
      wrapper.append(pre, button);
      let resetTimer;

      button.addEventListener("click", async () => {
        const copied = await copyText(code.textContent);
        if (!copied) {
          const selection = window.getSelection();
          const range = document.createRange();
          range.selectNodeContents(code);
          selection?.removeAllRanges();
          selection?.addRange(range);
        }
        button.textContent = copied ? "已复制" : "已选中";
        button.dataset.state = copied ? "copied" : "selected";
        window.clearTimeout(resetTimer);
        resetTimer = window.setTimeout(() => {
          button.textContent = "复制代码";
          delete button.dataset.state;
        }, 1700);
      });
    }
  }

  function setupPageContents() {
    const links = document.querySelectorAll(':is(.page-toc, .article-toc) a[href^="#"]');
    if (!links.length) {
      return;
    }

    function highlightFragment() {
      for (const link of links) {
        if (link.hash === location.hash) {
          link.setAttribute("aria-current", "location");
        } else {
          link.removeAttribute("aria-current");
        }
      }
    }

    highlightFragment();
    window.addEventListener("hashchange", highlightFragment);
  }

  setupSingleFile();
  setupTheme();
  setupMenu();
  setupSearch();
  setupCodeCopy();
  setupPageContents();
})();

(() => {
  "use strict";

  const REPO = "sheilacraig/LiteText";
  const RELEASES_URL = `https://github.com/${REPO}/releases`;
  const THEME_KEY = "litetext-site-theme";

  const root = document.documentElement;
  const reduceMotionQuery = window.matchMedia("(prefers-reduced-motion: reduce)");
  const finePointerQuery = window.matchMedia("(hover: hover) and (pointer: fine)");
  const prefersReducedMotion = () => reduceMotionQuery.matches;

  /* ------------------------------------------------------------------------
     Theme: saved choice → system preference → fallback
     ------------------------------------------------------------------------ */

  const themeBtn = document.getElementById("theme-toggle");
  const themeLabel = document.getElementById("theme-label");
  const themeColorMeta = document.querySelector('meta[name="theme-color"]');
  const systemThemeQuery = window.matchMedia("(prefers-color-scheme: dark)");

  const readSavedTheme = () => {
    try {
      const saved = window.localStorage.getItem(THEME_KEY);
      return saved === "dark" || saved === "light" ? saved : null;
    } catch {
      return null;
    }
  };

  const applyTheme = (theme, persist = false) => {
    const next = theme === "dark" ? "dark" : "light";
    root.dataset.theme = next;

    if (persist) {
      try {
        window.localStorage.setItem(THEME_KEY, next);
      } catch {
        /* Storage can be blocked; the theme still applies for this visit. */
      }
    }

    if (themeColorMeta) {
      themeColorMeta.setAttribute("content", next === "dark" ? "#0c0e11" : "#f4f0e6");
    }

    const targetLabel = next === "dark" ? "浅色" : "深色";
    if (themeBtn) {
      themeBtn.setAttribute("aria-label", `切换到${targetLabel}主题`);
      themeBtn.setAttribute("title", `切换到${targetLabel}主题`);
    }
    if (themeLabel) {
      themeLabel.textContent = targetLabel;
    }
  };

  applyTheme(readSavedTheme() || (root.dataset.theme === "dark" ? "dark" : "light"));

  if (themeBtn) {
    themeBtn.addEventListener("click", () => {
      applyTheme(root.dataset.theme === "dark" ? "light" : "dark", true);
    });
  }

  if (typeof systemThemeQuery.addEventListener === "function") {
    systemThemeQuery.addEventListener("change", (event) => {
      if (!readSavedTheme()) {
        applyTheme(event.matches ? "dark" : "light");
      }
    });
  }

  /* ------------------------------------------------------------------------
     Scroll progress + current-section navigation
     ------------------------------------------------------------------------ */

  const navbar = document.querySelector(".navbar");
  const progressBar = document.getElementById("scroll-progress-bar");
  const navLinks = Array.from(document.querySelectorAll(".nav-links a"));
  const navSections = navLinks
    .map((link) => {
      const href = link.getAttribute("href") || "";
      return href.startsWith("#") ? document.querySelector(href) : null;
    })
    .filter(Boolean);

  let scrollFramePending = false;

  const updateScrollUI = () => {
    scrollFramePending = false;

    const scrollTop = window.scrollY || window.pageYOffset || 0;
    const doc = document.documentElement;
    const maxScroll = Math.max(0, doc.scrollHeight - window.innerHeight);
    const ratio = maxScroll > 0 ? Math.min(1, Math.max(0, scrollTop / maxScroll)) : 0;

    if (progressBar) {
      progressBar.style.transform = `scaleX(${ratio.toFixed(4)})`;
    }
    if (navbar) {
      navbar.classList.toggle("is-scrolled", scrollTop > 8);
    }

    let activeId = null;
    if (maxScroll > 0 && scrollTop >= maxScroll - 2) {
      activeId = navSections.length ? navSections[navSections.length - 1].id : null;
    } else {
      const probe = Math.min(window.innerHeight * 0.32, 320);
      const hit = navSections.find((section) => {
        const rect = section.getBoundingClientRect();
        return rect.top <= probe && rect.bottom > probe;
      });
      activeId = hit ? hit.id : null;
    }

    navLinks.forEach((link) => {
      const isActive = Boolean(activeId) && link.getAttribute("href") === `#${activeId}`;
      link.classList.toggle("is-active", isActive);
      if (isActive) {
        link.setAttribute("aria-current", "location");
      } else {
        link.removeAttribute("aria-current");
      }
    });
  };

  const requestScrollUI = () => {
    if (!scrollFramePending) {
      scrollFramePending = true;
      window.requestAnimationFrame(updateScrollUI);
    }
  };

  window.addEventListener("scroll", requestScrollUI, { passive: true });
  window.addEventListener("resize", requestScrollUI, { passive: true });
  window.addEventListener("load", requestScrollUI, { once: true });
  updateScrollUI();

  /* ------------------------------------------------------------------------
     Scroll reveal
     ------------------------------------------------------------------------ */

  const revealElements = Array.from(document.querySelectorAll("[data-reveal]"));

  if (!prefersReducedMotion() && "IntersectionObserver" in window) {
    root.classList.add("reveal-ready");
    const revealObserver = new IntersectionObserver(
      (entries, observer) => {
        entries.forEach((entry) => {
          if (entry.isIntersecting) {
            entry.target.classList.add("is-inview");
            observer.unobserve(entry.target);
          }
        });
      },
      { threshold: 0.08, rootMargin: "0px 0px -6% 0px" }
    );
    revealElements.forEach((element) => revealObserver.observe(element));
  } else {
    revealElements.forEach((element) => element.classList.add("is-inview"));
  }

  /* ------------------------------------------------------------------------
     Feature showcase tabs
     ------------------------------------------------------------------------ */

  const SHOWCASE = [
    {
      id: "editor",
      title: "多标签、分屏与文本样式",
      desc: "左边记中文清单、给重点标个颜色，右边对照 JSON 或代码，两边互不影响。",
      img: "images/editor.png",
      alt: "LiteText 主界面：分屏对照、文本样式与语法高亮",
      points: [
        "粗体、颜色等样式单独存，纯文本文件里不会混进多余标记",
        "13 种常见格式自动高亮，也可以在右下角状态栏手动切",
        "BOM 和 LF / CRLF / CR 换行原样保留，不擅自改动原文"
      ]
    },
    {
      id: "find",
      title: "查找、计数与替换预览",
      desc: "支持浅色、深色和跟随系统主题。查找栏在后台统计命中数，改替换词只刷新预览，不会反复扫全文。",
      img: "images/find-replace.png",
      alt: "LiteText 查找与替换（深色主题）",
      points: [
        "支持区分大小写，也可以只把查找替换限定在当前选区",
        "不区分大小写时按 Unicode 规则匹配，替换位置仍对齐原始字节",
        "大范围替换分批执行，中途取消会完整回滚"
      ]
    },
    {
      id: "regex",
      title: "正则查找与批量处理",
      desc: "改多处内容或查整个目录时，先列出所有命中行和替换后的样子，勾选确认后再写入。",
      img: "images/regex.png",
      alt: "LiteText 正则查找替换与预览",
      points: [
        "支持当前文档、整个目录正则查找替换，以及多条规则一起跑",
        "每条命中都会对照显示原文和替换预览，可以只勾需要的行",
        "支持把命中的内容直接提取到一个新标签里"
      ]
    },
    {
      id: "table",
      title: "CSV / TSV 表格视图",
      desc: "看逗号或制表符分隔的数据不用切软件，直接按表格浏览和修改，确认后写回原文件。",
      img: "images/table.png",
      alt: "LiteText CSV / TSV 表格视图",
      points: [
        "支持增删列、批量填充、排序、筛选和导出",
        "选中一列就能在底部看到非空数、数值个数、合计和均值",
        "同一菜单下还有 JSON / XML 校验格式化和文件对比"
      ]
    },
    {
      id: "large",
      title: "大文件分段浏览与工具",
      desc: "打开 100 MB 以上的 UTF-8 文件会自动切到分段模式，只加载当前窗口，翻日志不会卡死。",
      img: "images/large-file.png",
      alt: "LiteText 大文件工具",
      points: [
        "支持按字节偏移、文件进度百分比或行号直接跳转",
        "可以按字节区间切一段出来放到新标签，不动原文件",
        "内置外部排序去重、文件拆分合并和流式正则筛选"
      ]
    },
    {
      id: "ai",
      title: "可选的 AI 辅助（默认关闭）",
      desc: "默认关闭，不发任何请求。需要时可以接本地模型（默认 127.0.0.1:1234）或其他 OpenAI 兼容接口。",
      img: "images/ai-preview.png",
      alt: "LiteText AI 请求预览与逐项授权",
      points: [
        "每次发送前都会弹窗给你看实际要发的全文，附加字段逐项勾选",
        "API Key 用 Windows DPAPI 加密保存，不同接口地址互相隔离",
        "返回结果不会自动覆盖正文，需要手动确认后才插入"
      ]
    }
  ];

  const tabBtns = Array.from(document.querySelectorAll(".tab-btn"));
  const showcasePanel = document.getElementById("showcase-panel");
  const showcaseText = document.querySelector(".showcase-text");
  const showcaseZoom = document.getElementById("showcase-zoom");
  const scIndex = document.getElementById("sc-index");
  const scTitle = document.getElementById("sc-title");
  const scDesc = document.getElementById("sc-desc");
  const scPoints = document.getElementById("sc-points");
  const scImg = document.getElementById("sc-img");
  const showcasePrev = document.getElementById("showcase-prev");
  const showcaseNext = document.getElementById("showcase-next");

  let currentShowcaseIndex = 0;
  let swapTimer = 0;

  const retriggerSwap = (element) => {
    if (!element) return;
    element.classList.remove("is-swapping");
    // Reading offsetWidth lets the browser restart the CSS animation.
    void element.offsetWidth;
    element.classList.add("is-swapping");
  };

  const setShowcase = (id, options = {}) => {
    const { animate = true, focusTab = false } = options;
    const foundIndex = SHOWCASE.findIndex((item) => item.id === id);
    const nextIndex = foundIndex === -1 ? 0 : foundIndex;
    const item = SHOWCASE[nextIndex];
    const changed = nextIndex !== currentShowcaseIndex;

    currentShowcaseIndex = nextIndex;

    tabBtns.forEach((button) => {
      const selected = button.dataset.tab === item.id;
      button.setAttribute("aria-selected", selected ? "true" : "false");
      button.tabIndex = selected ? 0 : -1;
      button.classList.toggle("active", selected);
    });

    if (scIndex) {
      scIndex.textContent = String(nextIndex + 1).padStart(2, "0");
    }
    if (scTitle) {
      scTitle.textContent = item.title;
    }
    if (scDesc) {
      scDesc.textContent = item.desc;
    }
    if (scPoints) {
      const fragment = document.createDocumentFragment();
      item.points.forEach((point) => {
        const li = document.createElement("li");
        li.textContent = point;
        fragment.appendChild(li);
      });
      scPoints.replaceChildren(fragment);
    }
    if (scImg) {
      scImg.src = item.img;
      scImg.alt = item.alt;
    }
    if (showcasePanel) {
      showcasePanel.setAttribute("aria-labelledby", `tab-${item.id}`);
    }
    if (showcaseZoom) {
      showcaseZoom.setAttribute("aria-label", `放大查看：${item.title}`);
    }
    if (focusTab) {
      const matchingTab = tabBtns.find((button) => button.dataset.tab === item.id);
      if (matchingTab) matchingTab.focus({ preventScroll: true });
    }

    if (changed && animate && !prefersReducedMotion()) {
      window.clearTimeout(swapTimer);
      retriggerSwap(showcaseText);
      retriggerSwap(scImg);
      swapTimer = window.setTimeout(() => {
        showcaseText?.classList.remove("is-swapping");
        scImg?.classList.remove("is-swapping");
      }, 520);
    }
  };

  tabBtns.forEach((button, index) => {
    button.addEventListener("click", () => setShowcase(button.dataset.tab || "editor"));

    button.addEventListener("keydown", (event) => {
      let nextIndex = null;
      if (event.key === "ArrowRight") nextIndex = (index + 1) % tabBtns.length;
      if (event.key === "ArrowLeft") nextIndex = (index - 1 + tabBtns.length) % tabBtns.length;
      if (event.key === "Home") nextIndex = 0;
      if (event.key === "End") nextIndex = tabBtns.length - 1;
      if (nextIndex === null) return;

      event.preventDefault();
      setShowcase(tabBtns[nextIndex].dataset.tab || "editor", { focusTab: true });
    });
  });

  showcasePrev?.addEventListener("click", () => {
    const previous = SHOWCASE[(currentShowcaseIndex - 1 + SHOWCASE.length) % SHOWCASE.length];
    setShowcase(previous.id);
  });

  showcaseNext?.addEventListener("click", () => {
    const next = SHOWCASE[(currentShowcaseIndex + 1) % SHOWCASE.length];
    setShowcase(next.id);
  });

  setShowcase("editor", { animate: false });

  // Warm the other screenshots after the first paint so tab switches feel instant.
  const warmShowcaseImages = () => {
    SHOWCASE.forEach((item) => {
      const image = new Image();
      image.src = item.img;
    });
  };
  if ("requestIdleCallback" in window) {
    window.requestIdleCallback(warmShowcaseImages, { timeout: 2600 });
  } else {
    window.setTimeout(warmShowcaseImages, 1400);
  }

  /* ------------------------------------------------------------------------
     Lightbox (native <dialog>, with a simple fallback)
     ------------------------------------------------------------------------ */

  const lightbox = document.getElementById("lightbox");
  const lightboxImg = document.getElementById("lightbox-img");
  const lightboxCaption = document.getElementById("lightbox-caption");
  const lightboxClose = document.getElementById("lightbox-close");
  let lastZoomTrigger = null;

  const restoreLightboxFocus = () => {
    root.classList.remove("lightbox-open");
    if (lastZoomTrigger && document.contains(lastZoomTrigger)) {
      lastZoomTrigger.focus({ preventScroll: true });
    }
  };

  const closeLightbox = () => {
    if (!lightbox) return;
    if (typeof lightbox.close === "function" && lightbox.open) {
      lightbox.close();
    } else if (lightbox.hasAttribute("open")) {
      lightbox.removeAttribute("open");
      restoreLightboxFocus();
    }
  };

  const openLightbox = (trigger) => {
    if (!lightbox || !lightboxImg) return;
    const image = trigger.tagName === "IMG" ? trigger : trigger.querySelector("img");
    if (!image) return;

    lastZoomTrigger = trigger;
    lightboxImg.src = image.currentSrc || image.src;
    lightboxImg.alt = image.alt || "";
    if (lightboxCaption) {
      lightboxCaption.textContent = image.alt || "";
    }
    root.classList.add("lightbox-open");

    if (typeof lightbox.showModal === "function") {
      if (!lightbox.open) lightbox.showModal();
    } else {
      lightbox.setAttribute("open", "");
    }
  };

  document.querySelectorAll("[data-zoomable]").forEach((trigger) => {
    trigger.addEventListener("click", () => openLightbox(trigger));
  });

  lightbox?.addEventListener("click", (event) => {
    if (event.target === lightbox) closeLightbox();
  });
  lightboxClose?.addEventListener("click", closeLightbox);
  lightbox?.addEventListener("close", restoreLightboxFocus);
  lightbox?.addEventListener("cancel", () => {
    // Native dialogs fire "close" after cancel; this keeps the fallback path in sync too.
    root.classList.remove("lightbox-open");
  });
  document.addEventListener("keydown", (event) => {
    if (
      event.key === "Escape" &&
      lightbox?.hasAttribute("open") &&
      typeof lightbox.showModal !== "function"
    ) {
      closeLightbox();
    }
  });

  /* ------------------------------------------------------------------------
     CLI copy
     ------------------------------------------------------------------------ */

  const copyBtn = document.getElementById("copy-cli");
  const cliCode = document.getElementById("cli-code");
  const copyStatus = document.getElementById("copy-status");
  let copyResetTimer = 0;

  const fallbackCopy = (text) => {
    const helper = document.createElement("textarea");
    helper.value = text;
    helper.setAttribute("readonly", "");
    helper.style.position = "fixed";
    helper.style.top = "0";
    helper.style.left = "-9999px";
    helper.style.opacity = "0";
    document.body.appendChild(helper);
    helper.select();
    let copied = false;
    try {
      copied = document.execCommand("copy");
    } catch {
      copied = false;
    }
    helper.remove();
    return copied;
  };

  copyBtn?.addEventListener("click", async () => {
    const text = cliCode ? cliCode.textContent.trim() : "";
    if (!text) return;

    let copied = false;
    try {
      if (navigator.clipboard && typeof navigator.clipboard.writeText === "function") {
        await navigator.clipboard.writeText(text);
        copied = true;
      }
    } catch {
      copied = false;
    }
    if (!copied) copied = fallbackCopy(text);

    copyBtn.textContent = copied ? "已复制" : "复制失败";
    copyBtn.classList.toggle("is-copied", copied);
    if (copyStatus) {
      copyStatus.textContent = copied ? "命令已复制到剪贴板" : "复制失败，请手动选择命令文本";
    }

    window.clearTimeout(copyResetTimer);
    copyResetTimer = window.setTimeout(() => {
      copyBtn.textContent = "复制";
      copyBtn.classList.remove("is-copied");
      if (copyStatus) copyStatus.textContent = "";
    }, 1900);
  });

  /* ------------------------------------------------------------------------
     GitHub release: hydrate the direct download links when available.
     The fallback is always the GitHub Releases page in the static HTML.
     ------------------------------------------------------------------------ */

  const heroDownload = document.getElementById("hero-download");
  const setupBtn = document.getElementById("download-setup");
  const portableBtn = document.getElementById("download-portable");
  const releaseStatus = document.getElementById("release-status");

  const assetUrl = (asset) =>
    asset && typeof asset.browser_download_url === "string" ? asset.browser_download_url : "";

  const hydrateRelease = async () => {
    if (!heroDownload && !setupBtn && !portableBtn && !releaseStatus) return;

    const controller = new AbortController();
    const timeout = window.setTimeout(() => controller.abort(), 7000);

    try {
      const response = await fetch(`https://api.github.com/repos/${REPO}/releases/latest`, {
        headers: { Accept: "application/vnd.github+json" },
        signal: controller.signal
      });
      if (!response.ok) return;

      const data = await response.json();
      if (!data || typeof data.tag_name !== "string" || !data.tag_name) return;

      const assets = Array.isArray(data.assets) ? data.assets : [];
      const setupAsset = assets.find(
        (asset) => asset && typeof asset.name === "string" && /\.exe$/i.test(asset.name) && assetUrl(asset)
      );
      const portableAsset =
        assets.find(
          (asset) =>
            asset &&
            typeof asset.name === "string" &&
            /portable.*\.zip$/i.test(asset.name) &&
            assetUrl(asset)
        ) ||
        assets.find(
          (asset) => asset && typeof asset.name === "string" && /\.zip$/i.test(asset.name) && assetUrl(asset)
        );

      if (heroDownload) {
        const releasePage = typeof data.html_url === "string" ? data.html_url : RELEASES_URL;
        heroDownload.href = setupAsset ? assetUrl(setupAsset) : releasePage;
        heroDownload.textContent = `下载 ${data.tag_name} (Windows x64)`;
      }
      if (setupBtn && setupAsset) {
        setupBtn.href = assetUrl(setupAsset);
        setupBtn.textContent = `下载安装版 ${data.tag_name} (.exe)`;
      }
      if (portableBtn && portableAsset) {
        portableBtn.href = assetUrl(portableAsset);
        portableBtn.textContent = `下载便携版 ${data.tag_name} (.zip)`;
      }
      if (releaseStatus) {
        const pending = data.tag_name === "v0.1.1" ? " · v0.2.0 尚未发布" : "";
        releaseStatus.textContent = `当前最新正式版：${data.tag_name}${pending} · Windows 10 / 11 x64 · MIT 开源`;
      }
    } catch {
      /* Offline, rate-limited, or blocked: the static Releases links still work. */
    } finally {
      window.clearTimeout(timeout);
    }
  };

  hydrateRelease();

  /* ------------------------------------------------------------------------
     Small pointer-driven accents (desktop, fine pointers, motion allowed)
     ------------------------------------------------------------------------ */

  if (!prefersReducedMotion() && finePointerQuery.matches) {
    const heroVisual = document.querySelector(".hero-visual");
    const heroWindow = document.getElementById("hero-window");

    if (heroVisual && heroWindow) {
      const resetTilt = () => {
        heroVisual.classList.remove("is-tilting");
        heroWindow.style.setProperty("--tilt-x", "0deg");
        heroWindow.style.setProperty("--tilt-y", "0deg");
      };

      heroVisual.addEventListener("pointermove", (event) => {
        const rect = heroVisual.getBoundingClientRect();
        if (!rect.width || !rect.height) return;
        const px = (event.clientX - rect.left) / rect.width - 0.5;
        const py = (event.clientY - rect.top) / rect.height - 0.5;

        heroVisual.classList.add("is-tilting");
        heroWindow.style.setProperty("--tilt-x", `${(-py * 4.5).toFixed(2)}deg`);
        heroWindow.style.setProperty("--tilt-y", `${(px * 6).toFixed(2)}deg`);
      });
      heroVisual.addEventListener("pointerleave", resetTilt);
      heroVisual.addEventListener("pointercancel", resetTilt);
    }

    document.querySelectorAll(".feature-card").forEach((card) => {
      card.addEventListener("pointermove", (event) => {
        const rect = card.getBoundingClientRect();
        if (!rect.width || !rect.height) return;
        card.style.setProperty("--mx", `${event.clientX - rect.left}px`);
        card.style.setProperty("--my", `${event.clientY - rect.top}px`);
      });
    });
  }
})();

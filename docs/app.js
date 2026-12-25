(() => {
  const REPO = "sheilacraig/LiteText";
  const RELEASES_URL = `https://github.com/${REPO}/releases`;

  // Theme handling (light / dark)
  const root = document.documentElement;
  const themeBtn = document.getElementById("theme-toggle");
  const themeLabel = document.getElementById("theme-label");

  const applyTheme = (theme) => {
    root.setAttribute("data-theme", theme);
    if (themeLabel) {
      themeLabel.textContent = theme === "dark" ? "浅色" : "深色";
    }
  };

  const savedTheme = localStorage.getItem("litetext-site-theme");
  const initialTheme =
    savedTheme ||
    (window.matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light");
  applyTheme(initialTheme);

  if (themeBtn) {
    themeBtn.addEventListener("click", () => {
      const next = root.getAttribute("data-theme") === "dark" ? "light" : "dark";
      localStorage.setItem("litetext-site-theme", next);
      applyTheme(next);
    });
  }

  // Interactive feature showcase tabs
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

  const tabBtns = document.querySelectorAll(".tab-btn");
  const scTitle = document.getElementById("sc-title");
  const scDesc = document.getElementById("sc-desc");
  const scPoints = document.getElementById("sc-points");
  const scImg = document.getElementById("sc-img");

  const renderShowcase = (id) => {
    const item = SHOWCASE.find((s) => s.id === id) || SHOWCASE[0];
    tabBtns.forEach((btn) => btn.classList.toggle("active", btn.dataset.tab === item.id));
    if (scTitle) scTitle.textContent = item.title;
    if (scDesc) scDesc.textContent = item.desc;
    if (scImg) {
      scImg.src = item.img;
      scImg.alt = item.alt;
    }
    if (scPoints) {
      scPoints.innerHTML = item.points.map((p) => `<li>${p}</li>`).join("");
    }
  };

  tabBtns.forEach((btn) => {
    btn.addEventListener("click", () => renderShowcase(btn.dataset.tab));
  });
  renderShowcase("editor");

  // Image lightbox
  const lightbox = document.getElementById("lightbox");
  const lightboxImg = document.getElementById("lightbox-img");
  document.querySelectorAll("[data-zoomable]").forEach((el) => {
    el.addEventListener("click", () => {
      const img = el.tagName === "IMG" ? el : el.querySelector("img");
      if (!img || !lightbox || !lightboxImg) return;
      lightboxImg.src = img.src;
      lightboxImg.alt = img.alt;
      lightbox.classList.add("open");
    });
  });

  if (lightbox) {
    lightbox.addEventListener("click", () => lightbox.classList.remove("open"));
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape") lightbox.classList.remove("open");
    });
  }

  // Copy CLI snippet
  const copyBtn = document.getElementById("copy-cli");
  const cliCode = document.getElementById("cli-code");
  if (copyBtn && cliCode) {
    copyBtn.addEventListener("click", async () => {
      try {
        await navigator.clipboard.writeText(cliCode.textContent.trim());
        copyBtn.textContent = "已复制";
        setTimeout(() => {
          copyBtn.textContent = "复制";
        }, 1600);
      } catch {
        copyBtn.textContent = "复制失败";
      }
    });
  }

  // Fetch latest GitHub Release to hydrate direct download links
  const heroDownload = document.getElementById("hero-download");
  const setupBtn = document.getElementById("download-setup");
  const portableBtn = document.getElementById("download-portable");
  const releaseStatus = document.getElementById("release-status");

  fetch(`https://api.github.com/repos/${REPO}/releases/latest`)
    .then((res) => (res.ok ? res.json() : null))
    .then((data) => {
      if (!data || !data.tag_name) return;
      const assets = Array.isArray(data.assets) ? data.assets : [];
      const setupAsset = assets.find((a) => /\.exe$/i.test(a.name));
      const zipAsset = assets.find((a) => /portable.*\.zip$/i.test(a.name)) || assets.find((a) => /\.zip$/i.test(a.name));

      if (heroDownload) {
        heroDownload.href = setupAsset ? setupAsset.browser_download_url : data.html_url || RELEASES_URL;
        heroDownload.textContent = `下载 ${data.tag_name} (Windows x64)`;
      }
      if (setupBtn && setupAsset) {
        setupBtn.href = setupAsset.browser_download_url;
        setupBtn.textContent = `下载安装版 ${data.tag_name} (.exe)`;
      }
      if (portableBtn && zipAsset) {
        portableBtn.href = zipAsset.browser_download_url;
        portableBtn.textContent = `下载便携版 ${data.tag_name} (.zip)`;
      }
      if (releaseStatus) {
        releaseStatus.textContent = `当前最新版本：${data.tag_name} · Windows 10 / 11 x64 · MIT 开源`;
      }
    })
    .catch(() => {
      // Keep default links to GitHub Releases page
    });
})();

// Resolve the appearance before the stylesheet paints. Keep the system
// setting distinct from the current color so OS changes are followed live.
(() => {
  const root = document.documentElement;
  const system = matchMedia("(prefers-color-scheme: light)");
  const themeKey = "voltura-markdown-theme";
  const motionKey = "voltura-markdown-paused";

  function read(key) {
    try { return localStorage.getItem(key); } catch { return null; }
  }

  function store(key, value) {
    try { localStorage.setItem(key, value); } catch { /* Session-only appearance. */ }
  }

  const saved = read(themeKey);
  let mode = ["light", "dark"].includes(saved) ? saved : "system";
  let paused = read(motionKey) === "true";

  function applyAppearance() {
    const theme = mode === "system" ? (system.matches ? "light" : "dark") : mode;
    root.dataset.theme = theme;
    root.toggleAttribute("data-paused", paused);
    document.querySelector('meta[name="theme-color"]').content = theme === "light" ? "#f7fbfd" : "#050e19";
  }

  function artwork(name) {
    return "assets/" + name + "-" + root.dataset.theme + ".webp";
  }

  applyAppearance();
  const preload = document.createElement("link");
  preload.rel = "preload";
  preload.as = "image";
  preload.href = artwork("reader");
  document.head.append(preload);

  document.addEventListener("DOMContentLoaded", () => {
    const themes = document.querySelector(".themes");
    const gallery = document.querySelector(".features");
    const tabs = [...gallery.querySelectorAll("[data-view]")];
    const panel = document.querySelector("#preview");
    const demo = panel.querySelector(".window");
    const hero = document.querySelector(".hero-window");
    const enlarge = document.querySelector(".enlarge");
    const caption = document.createElement("p");
    const dialog = document.querySelector("dialog");
    const zoomed = dialog.querySelector(".zoomed");
    const horizontal = matchMedia("(max-width: 960px)");
    const motion = document.querySelector("#motion");
    const light = document.querySelector(".light");
    let active = tabs[0];
    let expanded;

    caption.className = "caption";
    demo.after(caption);
    themes.hidden = false;
    gallery.setAttribute("role", "tablist");
    panel.setAttribute("role", "tabpanel");

    function orientation() {
      gallery.setAttribute("aria-orientation", horizontal.matches ? "horizontal" : "vertical");
    }
    orientation();
    horizontal.addEventListener("change", orientation);

    function show(link, shot, description) {
      let image = link.querySelector("img");
      if (!image) {
        image = new Image();
        image.decoding = "async";
        if (link === hero) image.fetchPriority = "high";
        else image.loading = "lazy";
        link.append(image);
      }
      const url = artwork(shot);
      image.alt = description;
      if (image.getAttribute("src") !== url) image.src = url;
      link.href = url;
    }

    function choose(tab) {
      active = tab;
      panel.setAttribute("aria-labelledby", tab.querySelector("span").id);
      for (const item of tabs) {
        const selected = item === tab;
        item.setAttribute("aria-selected", String(selected));
        item.tabIndex = selected ? 0 : -1;
        item.href = artwork(item.dataset.view);
        item.querySelector("use").setAttribute("href", selected ? "#arrow" : "#chevron");
      }
      caption.textContent = tab.querySelector(".description").textContent;
      demo.setAttribute("aria-label", "Enlarge " + tab.querySelector("span").textContent.trim().toLowerCase());
      show(demo, tab.dataset.view, tab.dataset.alt);
      enlarge.href = demo.href;
    }

    tabs.forEach((tab, index) => {
      tab.setAttribute("role", "tab");
      tab.setAttribute("aria-controls", panel.id);
      const icon = document.createElementNS("http://www.w3.org/2000/svg", "svg");
      icon.setAttribute("aria-hidden", "true");
      icon.append(document.createElementNS(icon.namespaceURI, "use"));
      const label = tab.querySelector("span");
      label.id = tab.id + "-label";
      label.append(icon);
      tab.addEventListener("click", event => {
        if (event.ctrlKey || event.metaKey || event.shiftKey) return;
        event.preventDefault();
        choose(tab);
      });
      tab.addEventListener("keydown", event => {
        const previous = horizontal.matches ? "ArrowLeft" : "ArrowUp";
        const next = horizontal.matches ? "ArrowRight" : "ArrowDown";
        let target;
        if (event.key === previous) target = (index + tabs.length - 1) % tabs.length;
        else if (event.key === next) target = (index + 1) % tabs.length;
        else if (event.key === "Home") target = 0;
        else if (event.key === "End") target = tabs.length - 1;
        else if (event.key === " ") target = index;
        else return;
        event.preventDefault();
        tabs[target].focus();
        choose(tabs[target]);
      });
    });

    function refresh() {
      applyAppearance();
      for (const input of themes.querySelectorAll("input")) input.checked = input.value === mode;
      show(hero, "reader", hero.dataset.alt);
      choose(active);
      if (dialog.open) expand(expanded);
    }

    themes.addEventListener("change", event => {
      mode = event.target.value;
      store(themeKey, mode);
      refresh();
    });
    system.addEventListener("change", () => { if (mode === "system") refresh(); });
    refresh();

    function expand(source) {
      expanded = source;
      const image = source.querySelector("img").cloneNode();
      image.loading = "eager";
      zoomed.replaceChildren(image);
      zoomed.classList.remove("actual");
      zoomed.scrollTo(0, 0);
      zoomed.setAttribute("aria-pressed", "false");
      if (!dialog.open) dialog.showModal();
    }

    for (const link of [hero, demo, enlarge]) {
      link.setAttribute("aria-haspopup", "dialog");
      link.addEventListener("click", event => {
        if (!dialog.showModal || event.ctrlKey || event.metaKey || event.shiftKey) return;
        event.preventDefault();
        expand(link === enlarge ? demo : link);
      });
    }
    dialog.addEventListener("click", event => {
      if (event.target === dialog) dialog.close();
    });
    dialog.addEventListener("close", () => {
      zoomed.replaceChildren();
      expanded = null;
    });
    zoomed.setAttribute("role", "button");
    zoomed.setAttribute("aria-label", "View at full size");
    zoomed.tabIndex = 0;
    zoomed.addEventListener("keydown", event => {
      if (event.key === " " || event.key === "Enter") {
        event.preventDefault();
        zoomed.click();
      }
    });
    zoomed.addEventListener("click", event => {
      const area = zoomed.getBoundingClientRect();
      const x = event.detail ? (event.clientX - area.left) / area.width : .5;
      const y = event.detail ? (event.clientY - area.top) / area.height : .5;
      const actual = zoomed.classList.toggle("actual");
      zoomed.setAttribute("aria-pressed", String(actual));
      zoomed.scrollTo(
        actual ? x * zoomed.scrollWidth - zoomed.clientWidth / 2 : 0,
        actual ? y * zoomed.scrollHeight - zoomed.clientHeight / 2 : 0
      );
    });

    function updateMotion() {
      root.toggleAttribute("data-paused", paused);
      motion.querySelector("use").setAttribute("href", paused ? "#play" : "#pause");
      motion.title = paused ? "Resume background motion" : "Pause background motion";
      motion.setAttribute("aria-label", motion.title);
    }
    motion.hidden = false;
    updateMotion();
    motion.addEventListener("click", () => {
      paused = !paused;
      store(motionKey, String(paused));
      updateMotion();
    });
    let pending = false, x = 0, y = 0;
    document.addEventListener("pointermove", event => {
      if (paused || event.pointerType !== "mouse") return;
      x = event.clientX;
      y = event.clientY;
      light.classList.add("on");
      if (!pending) {
        pending = true;
        requestAnimationFrame(() => {
          light.style.transform = "translate3d(" + x + "px," + y + "px,0)";
          pending = false;
        });
      }
    }, { passive: true });
    root.addEventListener("pointerleave", () => light.classList.remove("on"));
  });
})();

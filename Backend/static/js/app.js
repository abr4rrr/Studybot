// ==================================================================
// Site-wide behaviour: nav, scroll reveal, and small shared helpers.
// Plain JS, no framework -- this app is a handful of pages, and a
// build step would cost more than it saves here.
// ==================================================================

const $ = (id) => document.getElementById(id);
const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));

function esc(s) {
  return (s ?? "").toString().replace(/[&<>"']/g, c => ({
    "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"
  }[c]));
}

function faceModeName(mode) {
  return { relaxed: 'Relaxed', sleepy: 'Awake', angry: 'Exhausted', urgent: 'Overwhelmed' }[mode] || 'Relaxed';
}

// ---- nav ----
(function initNav() {
  const nav = document.querySelector('.nav');
  const toggle = document.querySelector('.nav-toggle');
  const links = document.querySelector('.nav-links');

  if (toggle && links) {
    toggle.addEventListener('click', () => {
      toggle.setAttribute('aria-expanded', String(links.classList.toggle('open')));
    });
  }
  if (nav) {
    const onScroll = () => nav.classList.toggle('scrolled', window.scrollY > 8);
    onScroll();
    window.addEventListener('scroll', onScroll, { passive: true });
  }
})();

// ---- settings ----
(function initSettings() {
  const settings = $('nav-settings');
  const motion = $('motion-preference');
  if (!settings || !motion) return;
  studybotMotion.watch(() => { motion.value = studybotMotion.preference; });
  motion.addEventListener('change', () => studybotMotion.setPreference(motion.value));

  document.addEventListener('click', event => {
    if (settings.open && !settings.contains(event.target)) settings.open = false;
  });
  document.addEventListener('keydown', event => {
    if (event.key === 'Escape' && settings.open) {
      settings.open = false;
      settings.querySelector('summary').focus();
    }
  });
})();

// ---- scroll reveal ----
// IntersectionObserver rather than a scroll handler: the browser does
// the intersection math off the main thread, so this doesn't fight the
// 3D viewer's render loop for frame budget.
(function initReveal() {
  const items = $$('.reveal');
  if (!items.length) return;

  if (!('IntersectionObserver' in window)) {
    items.forEach(el => el.classList.add('in'));
    return;
  }
  const io = new IntersectionObserver((entries) => {
    entries.forEach(entry => {
      if (entry.isIntersecting) {
        entry.target.classList.add('in');
        io.unobserve(entry.target); // reveal once, don't re-hide on scroll up
      }
    });
  }, { threshold: 0.12, rootMargin: '0px 0px -40px 0px' });

  studybotMotion.watch(reduced => {
    if (reduced) {
      io.disconnect();
      items.forEach(el => el.classList.add('in'));
    } else {
      items.filter(el => !el.classList.contains('in')).forEach(el => io.observe(el));
    }
  });
})();

// ---- shared formatting helpers ----

// Overdue / due-soon is computed against the browser's local clock.
// Fine for a single-user tool on your own devices; would need real
// timezone handling if this ever became multi-user.
function dueUrgencyClass(dateStr, done) {
  if (!dateStr || done) return "";
  const due = new Date(dateStr + "T00:00:00");
  const today = new Date();
  today.setHours(0, 0, 0, 0);
  const diff = Math.round((due - today) / 86400000);
  if (diff < 0) return "due-overdue";
  if (diff <= 3) return "due-soon";
  return "";
}

function daysUntil(dateStr) {
  if (!dateStr) return null;
  const d = new Date(dateStr + "T00:00:00");
  const today = new Date();
  today.setHours(0, 0, 0, 0);
  return Math.round((d - today) / 86400000);
}

function relativeDay(dateStr) {
  const n = daysUntil(dateStr);
  if (n === null) return "no date";
  if (n < 0) return `${Math.abs(n)}d overdue`;
  if (n === 0) return "today";
  if (n === 1) return "tomorrow";
  return `in ${n}d`;
}

function fmtDuration(totalMinutes) {
  const h = Math.floor(totalMinutes / 60);
  const m = Math.round(totalMinutes % 60);
  if (!h) return `${m}m`;
  return m ? `${h}h ${m}m` : `${h}h`;
}

function fmtDateTime(iso) {
  if (!iso) return "";
  const d = new Date(iso.endsWith('Z') || iso.includes('+') ? iso : iso + 'Z');
  return d.toLocaleString(undefined, {
    month: 'short', day: 'numeric', hour: 'numeric', minute: '2-digit'
  });
}

// Count-up for the big serif stat numbers. Skipped entirely when the
// user has asked for reduced motion -- the final value is set instantly.
function countUp(el, target, { duration = 900, suffix = "" } = {}) {
  if (!el) return;
  if (studybotMotion.reduced || !target) { el.textContent = target + suffix; return; }
  const start = performance.now();
  (function step(now) {
    if (studybotMotion.reduced) { el.textContent = target + suffix; return; }
    const t = Math.min(1, (now - start) / duration);
    const eased = 1 - Math.pow(1 - t, 3);
    el.textContent = Math.round(target * eased) + suffix;
    if (t < 1) requestAnimationFrame(step);
  })(start);
}

async function jsonFetch(url, opts) {
  const r = await fetch(url, opts);
  let data = null;
  try { data = await r.json(); } catch (e) { /* empty body */ }
  if (!r.ok) throw new Error((data && data.error) || `Request failed (${r.status})`);
  return data;
}

function postJSON(url, body) {
  return jsonFetch(url, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
}

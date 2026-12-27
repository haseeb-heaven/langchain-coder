#!/usr/bin/env node
/*
 * Generate the project catalogue for the C+ website from ONE metadata source:
 *
 *   website/showcase.projects.json   (which applications and games are showcased)
 * + the haseeb-heaven/awesome-c-plus repository (README, tests, benchmarks,
 *   screenshots, platform matrix, release table).
 *
 * Output:
 *   website/catalog.json           structured metadata used by tests and the UI
 *   website/projects/<slug>.html   one static page per showcased project
 *
 *   node website/scripts/build-catalog.mjs [--awesome <dir>] [--check]
 *
 * --awesome defaults to AWESOME_CPLUS_DIR, ../awesome-c-plus or ../../awesome-c-plus.
 * --check exits 1 when the committed catalog.json or a project page is stale.
 */
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const websiteDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

export const manifestPath = path.join(websiteDir, 'showcase.projects.json');
export const catalogPath = path.join(websiteDir, 'catalog.json');
export const projectsDir = path.join(websiteDir, 'projects');

const REPO = 'haseeb-heaven/awesome-c-plus';
const REPO_URL = `https://github.com/${REPO}`;
const RAW_URL = `https://raw.githubusercontent.com/${REPO}/develop`;
const BROWSER_PLAY_URL = 'https://haseeb-heaven.github.io/awesome-c-plus/?app=';
const RELEASE_TAG = 'v2.0.0';
const IMAGE_EXT = new Set(['.png', '.jpg', '.jpeg', '.webp', '.gif']);

const args = process.argv.slice(2);
const check = args.includes('--check');
const awesomeArgIndex = args.indexOf('--awesome');

function resolveAwesomeDir() {
  const dir = path.resolve(
    awesomeArgIndex >= 0 && args[awesomeArgIndex + 1]
      ? args[awesomeArgIndex + 1]
      : process.env.AWESOME_CPLUS_DIR ||
          [path.join(websiteDir, '..', 'awesome-c-plus'), path.join(websiteDir, '..', '..', 'awesome-c-plus')].find((p) =>
            fs.existsSync(path.join(p, 'README.md'))
          ) ||
          ''
  );
  if (!dir || !fs.existsSync(path.join(dir, 'README.md'))) {
    console.error('awesome-c-plus checkout not found; pass --awesome <dir> or set AWESOME_CPLUS_DIR');
    process.exit(2);
  }
  return dir;
}

export function escapeHtml(value) {
  return String(value ?? '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

function readIfExists(file) {
  return fs.existsSync(file) ? fs.readFileSync(file, 'utf8') : '';
}

function stripMarkdown(text) {
  return text
    .replace(/!\[[^\]]*\]\([^)]*\)/g, '')
    .replace(/\[([^\]]+)\]\([^)]*\)/g, '$1')
    .replace(/`([^`]+)`/g, '$1')
    .replace(/\*\*([^*]+)\*\*/g, '$1')
    .replace(/\*([^*]+)\*/g, '$1')
    .replace(/<[^>]+>/g, '')
    .replace(/\s+/g, ' ')
    .trim();
}

function parseReadmeIntro(markdown) {
  const lines = markdown.split('\n');
  const paragraphs = [];
  let current = [];
  let inFence = false;
  let seenHeading = false;
  const flush = () => {
    const text = stripMarkdown(current.join(' '));
    if (text && !/^!\[/.test(text) && text.length > 20) paragraphs.push(text);
    current = [];
  };
  for (const line of lines) {
    if (/^```/.test(line)) {
      inFence = !inFence;
      continue;
    }
    if (inFence) continue;
    if (/^#\s+/.test(line)) {
      if (seenHeading) break;
      seenHeading = true;
      continue;
    }
    if (/^##\s+/.test(line)) break;
    if (/^\s*$/.test(line)) {
      flush();
      continue;
    }
    if (/^!\[/.test(line.trim()) || /^<!--/.test(line.trim()) || /^\|/.test(line.trim()) || /^>/.test(line.trim())) continue;
    current.push(line.trim());
  }
  flush();
  return paragraphs.slice(0, 3);
}

function parseBenchmarks(readme) {
  const out = new Map();
  for (const line of readme.split('\n')) {
    const m = line.match(
      /^\|\s*\*\*\[([a-z0-9-]+)\]\((benchmarks\/[^)]+)\)\*\*\s*\|\s*(.*?)\s*\|\s*(.*?)\s*\|\s*(.*?)\s*\|\s*(.*?)\s*\|$/
    );
    if (!m) continue;
    const [, slug, resultsPath, benchmark, original, cplus, verdict] = m;
    out.set(slug, {
      benchmark,
      originalSeconds: original === '—' ? null : original,
      cplusSeconds: cplus === '—' ? null : cplus,
      verdict: verdict === '—' ? null : verdict,
      resultsPath,
      resultsUrl: `${REPO_URL}/blob/develop/${resultsPath}`
    });
  }
  return out;
}

function parseReleaseAssets(readme) {
  const assets = new Map();
  const re = /https:\/\/github\.com\/haseeb-heaven\/awesome-c-plus\/releases\/download\/v1\.0\.0\/([A-Za-z0-9._-]+)/g;
  for (const m of readme.matchAll(re)) {
    if (!assets.has(m[1])) assets.set(m[1], m[0]);
  }
  return assets;
}

function parsePlatformMatrix(markdown) {
  const rows = new Map();
  for (const line of markdown.split('\n')) {
    const m = line.match(/^\|\s*`([a-z0-9-]+)`\s*\|\s*([^|]+?)\s*\|\s*([^|]+?)\s*\|\s*([^|]+?)\s*\|\s*([^|]+?)\s*\|\s*([^|]+?)\s*\|\s*([^|]*?)\s*\|$/);
    if (!m) continue;
    rows.set(m[1], {
      group: m[2],
      macos: m[3],
      linux: m[4],
      windows: m[5],
      wasm: m[6] === '—' ? null : m[6],
      runtimeDeps: m[7] === '—' ? null : m[7]
    });
  }
  return rows;
}

function extractSection(markdown, headingPattern) {
  const lines = markdown.split('\n');
  let start = -1;
  for (let i = 0; i < lines.length; i++) {
    if (/^##\s+/.test(lines[i]) && headingPattern.test(lines[i])) {
      start = i;
      break;
    }
  }
  if (start < 0) return '';
  let end = lines.length;
  for (let i = start + 1; i < lines.length; i++) {
    if (/^##\s+/.test(lines[i])) {
      end = i;
      break;
    }
  }
  return lines.slice(start, end).join('\n');
}

function firstCodeBlock(section) {
  const m = section.match(/```[a-zA-Z0-9_-]*\n([\s\S]*?)```/);
  return m ? m[1].trimEnd() : '';
}

function testFiles(awesome, slug) {
  const dir = path.join(awesome, 'tests', slug);
  if (!fs.existsSync(dir)) return [];
  return fs
    .readdirSync(dir)
    .filter((name) => /^test_.*\.py$/.test(name))
    .sort();
}

function countTestFunctions(awesome, slug, files) {
  let count = 0;
  for (const file of files) {
    const source = readIfExists(path.join(awesome, 'tests', slug, file));
    count += (source.match(/^\s*def test_/gm) || []).length;
  }
  return count;
}

function screenshots(awesome, slug, primary) {
  const dir = path.join(awesome, 'docs', 'screenshots', slug);
  if (!fs.existsSync(dir)) return [];
  const primaryBase = primary.replace(new RegExp(`^${slug}-`), '');
  return fs
    .readdirSync(dir)
    .filter((name) => IMAGE_EXT.has(path.extname(name).toLowerCase()))
    .sort()
    .map((name) => ({
      name,
      repoPath: `docs/screenshots/${slug}/${name}`,
      url: `${RAW_URL}/docs/screenshots/${slug}/${name}`,
      primary: name === primary || name === primaryBase
    }));
}

function releaseDownloads(slug, assets) {
  const candidates = [
    { label: 'macOS arm64', suffix: 'macos-arm64', platform: 'macos' },
    { label: 'Linux x86_64', suffix: 'linux-x86_64', platform: 'linux' }
  ];
  const downloads = [];
  for (const candidate of candidates) {
    const archive = `${slug}-${candidate.suffix}.tar.gz`;
    const raw = `${slug}-${candidate.suffix}`;
    const name = assets.has(archive) ? archive : assets.has(raw) ? raw : null;
    if (name) downloads.push({ label: candidate.label, platform: candidate.platform, asset: name, url: assets.get(name) });
  }
  return downloads;
}

export function buildCatalog(awesome) {
  const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
  const readme = fs.readFileSync(path.join(awesome, 'README.md'), 'utf8');
  const benchmarks = parseBenchmarks(readme);
  const assets = parseReleaseAssets(readme);
  const matrix = parsePlatformMatrix(readIfExists(path.join(awesome, 'docs', 'PLATFORM_SUPPORT_MATRIX.md')));

  let awesomeCommit = null;
  try {
    awesomeCommit = execFileSync('git', ['-C', awesome, 'rev-parse', 'HEAD'], { encoding: 'utf8' }).trim();
  } catch {
    awesomeCommit = null;
  }

  const projects = manifest.projects.map((entry) => {
    const projectReadme = readIfExists(path.join(awesome, entry.folder, 'README.md'));
    const bench = benchmarks.get(entry.slug) || null;
    const platform = matrix.get(entry.slug) || null;
    const files = testFiles(awesome, entry.slug);
    const buildSection = extractSection(projectReadme, /^##\s+Build/i);
    const buildBlock = firstCodeBlock(buildSection);
    const testSection = extractSection(projectReadme, /^##\s+Tests?/i);
    const testBlock = firstCodeBlock(testSection);
    const hasDist = fs.existsSync(path.join(awesome, entry.folder, 'dist', `${entry.slug}-macos-arm64`));
    const downloads = releaseDownloads(entry.slug, assets);
    const shots = screenshots(awesome, entry.slug, entry.screenshot);
    const category = entry.tags.find((tag) => tag !== 'apps' && tag !== 'games') || entry.tags[0];

    return {
      slug: entry.slug,
      folder: entry.folder,
      kind: entry.tags.includes('games') ? 'game' : 'app',
      category,
      tags: entry.tags,
      summary: entry.summary,
      page: `projects/${entry.slug}.html`,
      description: parseReadmeIntro(projectReadme),
      screenshots: {
        primary: {
          file: entry.screenshot,
          path: `assets/showcase/${entry.screenshot}`,
          alt: entry.screenshotAlt,
          width: entry.screenshotWidth,
          height: entry.screenshotHeight
        },
        gallery: shots
      },
      build: {
        commands:
          buildBlock && buildBlock.includes(entry.folder)
            ? buildBlock
            : `cd ${entry.folder}\n${buildBlock || './build.sh --release'}`,
        run: entry.run,
        sourceUrl: `${REPO_URL}/tree/develop/${entry.folder}`,
        readmeUrl: `${REPO_URL}/blob/develop/${entry.folder}/README.md`
      },
      platform: {
        macosDist: hasDist ? 'yes' : 'no committed dist binary',
        macos: platform ? platform.macos : null,
        linux: platform ? platform.linux : null,
        windows: platform ? platform.windows : null,
        wasm: platform ? platform.wasm : null,
        browserApp: entry.browserApp || null,
        runtimeDeps: platform && platform.runtimeDeps ? platform.runtimeDeps.replace(/`/g, '') : null,
        downloads
      },
      tests: {
        files,
        testFunctions: countTestFunctions(awesome, entry.slug, files),
        command: testBlock
          ? testBlock.split('\n').find((line) => /pytest|unittest|python3/.test(line)) || null
          : files.length
            ? `python3 -m pytest tests/${entry.slug} -q`
            : null,
        readmeUrl: `${REPO_URL}/blob/develop/tests/${entry.slug}/README.md`
      },
      benchmark: bench,
      links: {
        source: `${REPO_URL}/tree/develop/${entry.folder}`,
        readme: `${REPO_URL}/blob/develop/${entry.folder}/README.md`,
        browser: entry.browserApp ? `${BROWSER_PLAY_URL}${entry.browserApp}` : null,
        release: `${REPO_URL}/releases/tag/${RELEASE_TAG}`
      }
    };
  });

  const categories = [];
  for (const project of projects) {
    let category = categories.find((c) => c.name === project.category);
    if (!category) {
      category = { name: project.category, kind: project.kind, count: 0 };
      categories.push(category);
    }
    category.count += 1;
  }

  return {
    schema: 1,
    description:
      'Generated by website/scripts/build-catalog.mjs from website/showcase.projects.json and the haseeb-heaven/awesome-c-plus repository. Do not edit by hand.',
    source: { manifest: 'showcase.projects.json', awesomeRepo: REPO, awesomeCommit, releaseTag: RELEASE_TAG },
    counts: {
      projects: projects.length,
      apps: projects.filter((p) => p.kind === 'app').length,
      games: projects.filter((p) => p.kind === 'game').length
    },
    categories,
    projects
  };
}

function renderPlatformTable(project) {
  const p = project.platform;
  const rows = [
    ['macOS arm64', p.macos ? `${p.macos}${p.macosDist === 'yes' ? ' (committed release build)' : ''}` : p.macosDist],
    ['Linux', p.linux || 'not in the platform matrix'],
    ['Windows', p.windows || 'not in the platform matrix'],
    ['WebAssembly', p.browserApp ? `browser demo (${p.browserApp})` : p.wasm || '—']
  ];
  const body = rows
    .map(([label, value]) => `          <tr><th scope="row">${escapeHtml(label)}</th><td>${escapeHtml(value)}</td></tr>`)
    .join('\n');
  const deps = p.runtimeDeps
    ? `\n        <p class="note">macOS runtime dependency: <code>${escapeHtml(p.runtimeDeps)}</code></p>`
    : '';
  return `        <table class="project-table">\n${body}\n        </table>${deps}`;
}

function renderDownloads(project) {
  const downloads = project.platform.downloads;
  if (!downloads.length) {
    return `        <p>No prebuilt archive for ${escapeHtml(project.slug)} is attached to the <a href="${REPO_URL}/releases/tag/${RELEASE_TAG}" target="_blank" rel="noopener noreferrer">${RELEASE_TAG} release</a> yet. Build it from source with the commands below.</p>`;
  }
  const links = downloads
    .map(
      (d) =>
        `        <a class="btn btn-secondary btn-sm" href="${escapeHtml(d.url)}" target="_blank" rel="noopener noreferrer">${escapeHtml(d.label)} archive</a>`
    )
    .join('\n');
  return `        <div class="showcase-item-actions">\n${links}\n        </div>`;
}

function renderGallery(project) {
  const primary = project.screenshots.primary;
  const extra = project.screenshots.gallery.filter((shot) => !shot.primary);
  const items = [
    `        <figure class="project-figure"><img src="../${escapeHtml(primary.path)}" alt="${escapeHtml(primary.alt)}" width="${primary.width}" height="${primary.height}" loading="lazy"><figcaption>${escapeHtml(primary.file)}</figcaption></figure>`
  ];
  for (const shot of extra) {
    items.push(
      `        <figure class="project-figure"><a href="${escapeHtml(shot.url)}" target="_blank" rel="noopener noreferrer"><img src="${escapeHtml(shot.url)}" alt="${escapeHtml(project.slug)} screenshot: ${escapeHtml(shot.name)}" loading="lazy"></a><figcaption>${escapeHtml(shot.name)}</figcaption></figure>`
    );
  }
  return `      <div class="project-gallery">\n${items.join('\n')}\n      </div>`;
}

function renderBenchmark(project) {
  const b = project.benchmark;
  if (!b) {
    return '        <p>No headline benchmark is listed for this project yet.</p>';
  }
  const rows = [
    ['Benchmark', b.benchmark],
    ['Original baseline (s)', b.originalSeconds ?? 'not applicable (own workload)'],
    ['C+ (s)', b.cplusSeconds ?? '—'],
    ['Verdict', b.verdict ?? 'Own workload (no external baseline)']
  ]
    .map(([label, value]) => `          <tr><th scope="row">${escapeHtml(label)}</th><td>${escapeHtml(value)}</td></tr>`)
    .join('\n');
  return `        <table class="project-table">\n${rows}\n        </table>
        <p class="note">Measured on Apple Silicon macOS with the C+ v0.4.0-alpha release build. Full table and method: <a href="${escapeHtml(b.resultsUrl)}" target="_blank" rel="noopener noreferrer">results.md</a>.</p>`;
}

function renderTests(project) {
  const t = project.tests;
  if (!t.files.length) {
    return '        <p>No Python end-to-end test suite is present in <code>tests/</code> for this project.</p>';
  }
  const list = t.files
    .map((file) => `<li><a href="${REPO_URL}/blob/develop/tests/${project.slug}/${file}" target="_blank" rel="noopener noreferrer"><code>tests/${project.slug}/${file}</code></a></li>`)
    .join('\n          ');
  const command = t.command || `python3 -m pytest tests/${project.slug} -q`;
  return `        <p>End-to-end suite: <strong>${t.testFunctions}</strong> test functions in ${t.files.length} file${t.files.length === 1 ? '' : 's'}.</p>
        <ul class="project-list">
          ${list}
        </ul>
        <pre><code>${escapeHtml(command)}</code></pre>
        <p class="note">The catalogue records the suite and its command; pass/fail is reported by the run on your machine (and in repository CI), not cached here.</p>`;
}

export function renderProjectPage(project, catalog) {
  const summary = escapeHtml(project.summary);
  const category = escapeHtml(project.category);
  const actions = [];
  if (project.links.browser) {
    actions.push(`<a class="btn btn-primary btn-sm" href="${escapeHtml(project.links.browser)}" target="_blank" rel="noopener noreferrer">Play in browser</a>`);
  }
  for (const d of project.platform.downloads) {
    actions.push(`<a class="btn btn-secondary btn-sm" href="${escapeHtml(d.url)}" target="_blank" rel="noopener noreferrer">Download ${escapeHtml(d.label)}</a>`);
  }
  actions.push(`<a class="btn btn-secondary btn-sm" href="${escapeHtml(project.links.source)}" target="_blank" rel="noopener noreferrer">Source on GitHub</a>`);
  actions.push(`<a class="btn btn-secondary btn-sm" href="${escapeHtml(project.links.readme)}" target="_blank" rel="noopener noreferrer">Project README</a>`);

  const description = (project.description.length ? project.description : [project.summary])
    .map((p) => `        <p>${escapeHtml(p)}</p>`)
    .join('\n');
  const commandLines = project.build.commands;
  const commitNote = catalog.source.awesomeCommit ? catalog.source.awesomeCommit.slice(0, 12) : 'developed';

  return `<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>${escapeHtml(project.slug)} — C+ showcase</title>
  <meta name="description" content="${summary}">
  <meta name="theme-color" content="#0a0a0a">
  <script>
    (function () {
      try {
        var saved = localStorage.getItem("cplus-theme");
        var prefersLight = window.matchMedia && window.matchMedia("(prefers-color-scheme: light)").matches;
        document.documentElement.setAttribute("data-theme", saved === "light" || saved === "dark" ? saved : (prefersLight ? "light" : "dark"));
      } catch (error) {}
    })();
  </script>
  <link rel="canonical" href="https://haseeb-heaven.github.io/c-plus/${escapeHtml(project.page)}">
  <link rel="icon" href="../assets/favicon.svg" type="image/svg+xml">
  <link rel="stylesheet" href="../assets/styles.css">
  <script src="../assets/main.js" defer></script>
</head>
<body>
  <!-- Generated by website/scripts/build-catalog.mjs from website/showcase.projects.json and awesome-c-plus@${escapeHtml(commitNote)}. Do not edit by hand. -->
  <a class="skip-link" href="#main">Skip to content</a>
  <header class="site-header">
    <div class="container">
      <a class="brand" href="../" aria-label="C+ home"><span class="brand-mark" aria-hidden="true">C+</span><span>C+</span></a>
      <div class="header-actions">
        <nav class="site-nav" aria-label="Primary">
          <a href="../">Home</a>
          <a href="../#showcase">Showcase</a>
          <a href="../docs/">Docs</a>
          <a href="../playground/">Playground</a>
          <a href="https://github.com/haseeb-heaven/c-plus" target="_blank" rel="noopener noreferrer">GitHub</a>
        </nav>
        <button class="theme-toggle" type="button" data-theme-toggle aria-label="Switch to light mode" title="Switch to light mode">◐</button>
      </div>
    </div>
  </header>

  <main id="main">
    <section class="section project-page">
      <div class="container">
        <nav class="breadcrumb" aria-label="Breadcrumb">
          <a href="../#showcase">← All apps &amp; games</a>
          <span aria-hidden="true">/</span>
          <a href="../#showcase" data-filter-category="${category}">${category}</a>
        </nav>

        <div class="project-head">
          <span class="section-kicker">${project.kind === 'game' ? 'Game' : 'Application'} · ${category}</span>
          <h1>${escapeHtml(project.slug)}</h1>
          <p class="lead">${summary}</p>
          <div class="showcase-item-actions">
            ${actions.join('\n            ')}
          </div>
        </div>

${renderGallery(project)}

        <div class="project-layout">
          <article class="project-main">
        <h2>About ${escapeHtml(project.slug)}</h2>
${description}

        <h2>Build and run</h2>
        <pre><code>${escapeHtml(commandLines)}</code></pre>
        ${project.build.run ? `<p class="note">Quick start: <code>${escapeHtml(project.build.run)}</code></p>` : ''}
        <p class="note">Source folder: <a href="${escapeHtml(project.build.sourceUrl)}" target="_blank" rel="noopener noreferrer">${escapeHtml(project.folder)}</a> · Build scripts: <code>build.sh</code> (macOS/Linux) and <code>build.ps1</code> (Windows).</p>

        <h2>Test results</h2>
${renderTests(project)}

        <h2>Benchmark</h2>
${renderBenchmark(project)}
          </article>

          <aside class="project-meta">
        <h2>Platform availability</h2>
${renderPlatformTable(project)}

        <h2>Release downloads</h2>
${renderDownloads(project)}

        <h2>Links</h2>
        <ul class="project-list">
          <li><a href="${escapeHtml(project.links.source)}" target="_blank" rel="noopener noreferrer">Source: ${escapeHtml(project.folder)}</a></li>
          <li><a href="${escapeHtml(project.links.readme)}" target="_blank" rel="noopener noreferrer">README</a></li>
          ${project.links.browser ? `<li><a href="${escapeHtml(project.links.browser)}" target="_blank" rel="noopener noreferrer">Play in browser</a></li>` : ''}
          <li><a href="${escapeHtml(project.links.release)}" target="_blank" rel="noopener noreferrer">${RELEASE_TAG} release</a></li>
          <li><a href="../#showcase" data-filter-category="${category}">More ${category}</a></li>
        </ul>
          </aside>
        </div>
      </div>
    </section>
  </main>

  <footer class="site-footer">
    <div class="container footer-inner">
      <span>© <span data-year>2026</span> C+ · Designed and handcrafted by Heaven · MIT License</span>
      <nav class="footer-links" aria-label="Footer">
        <a href="https://github.com/haseeb-heaven/c-plus" target="_blank" rel="noopener noreferrer">GitHub</a>
        <a href="../docs/">Docs</a>
        <a href="../playground/">Playground</a>
        <a href="https://github.com/haseeb-heaven/c-plus/releases" target="_blank" rel="noopener noreferrer">Releases</a>
        <a href="https://github.com/haseeb-heaven/c-plus/blob/alpha-version/LICENSE" target="_blank" rel="noopener noreferrer">MIT License</a>
      </nav>
    </div>
  </footer>
</body>
</html>
`;
}

function main() {
  const catalog = buildCatalog(resolveAwesomeDir());
  const catalogText = JSON.stringify(catalog, null, 2) + '\n';
  const pages = new Map(catalog.projects.map((project) => [project.slug, renderProjectPage(project, catalog)]));

  if (check) {
    const problems = [];
    if (!fs.existsSync(catalogPath) || fs.readFileSync(catalogPath, 'utf8') !== catalogText) {
      problems.push('website/catalog.json is stale');
    }
    for (const [slug, html] of pages) {
      const file = path.join(projectsDir, `${slug}.html`);
      if (!fs.existsSync(file) || fs.readFileSync(file, 'utf8') !== html) problems.push(`website/projects/${slug}.html is stale`);
    }
    if (problems.length) {
      console.error(problems.join('\n'));
      console.error('run: node website/scripts/build-catalog.mjs');
      process.exit(1);
    }
    console.log(`catalog is up to date (${catalog.projects.length} project pages)`);
    return;
  }

  fs.writeFileSync(catalogPath, catalogText);
  fs.mkdirSync(projectsDir, { recursive: true });
  for (const existing of fs.readdirSync(projectsDir)) {
    if (existing.endsWith('.html') && !pages.has(existing.replace(/\.html$/, ''))) {
      fs.unlinkSync(path.join(projectsDir, existing));
    }
  }
  for (const [slug, html] of pages) {
    fs.writeFileSync(path.join(projectsDir, `${slug}.html`), html);
  }
  console.log(`generated catalog.json and ${pages.size} project pages from ${catalog.counts.projects} showcased projects`);
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main();
}

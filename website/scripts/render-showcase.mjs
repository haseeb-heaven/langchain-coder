#!/usr/bin/env node
/*
 * Regenerate the #showcase section of website/index.html from
 * website/showcase.projects.json.
 *
 *   node website/scripts/render-showcase.mjs          # rewrite the cards, filters and count
 *   node website/scripts/render-showcase.mjs --check  # exit 1 if index.html is stale
 *
 * Every entry in the manifest is rendered: the manifest lists only applications
 * and games (libraries, frameworks, parsers and demos are not eligible) and the
 * heading count, category filters and card search text are derived from the same list.
 * Project detail pages live under website/projects/ and are generated from the
 * manifest plus awesome-c-plus by website/scripts/build-catalog.mjs.
 */
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const websiteDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
export const manifestPath = path.join(websiteDir, 'showcase.projects.json');
export const indexPath = path.join(websiteDir, 'index.html');

const REPO_URL = 'https://github.com/haseeb-heaven/awesome-c-plus';
const BROWSER_PLAY_URL = 'https://haseeb-heaven.github.io/awesome-c-plus/?app=';
const RELEASE_TAG = 'v2.0.0';

export const MARKERS = {
  countStart: '<!-- showcase:count:start -->',
  countEnd: '<!-- showcase:count:end -->',
  controlsStart: '<!-- showcase:controls:start -->',
  controlsEnd: '<!-- showcase:controls:end -->',
  cardsStart: '<!-- showcase:cards:start -->',
  cardsEnd: '<!-- showcase:cards:end -->'
};

function escapeHtml(value) {
  return String(value)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

export function loadManifest(file = manifestPath) {
  return JSON.parse(fs.readFileSync(file, 'utf8'));
}

export function showcaseProjects(manifest) {
  return manifest.projects;
}

export function projectCategory(project) {
  return project.tags.find((tag) => tag !== 'apps' && tag !== 'games') || project.tags[0];
}

export function categoriesOf(projects) {
  const categories = [];
  for (const project of projects) {
    const name = projectCategory(project);
    const existing = categories.find((c) => c.name === name);
    if (existing) existing.count += 1;
    else categories.push({ name, count: 1 });
  }
  return categories;
}

function renderCard(project, index) {
  const delay = [0, 80, 160][index % 3];
  const pageUrl = `projects/${escapeHtml(project.slug)}.html`;
  const readmeUrl = `${REPO_URL}/blob/develop/${project.folder}/README.md`;
  const category = projectCategory(project);
  const actions = [];
  if (project.browserApp) {
    actions.push(
      `              <a class="btn btn-primary btn-sm" href="${BROWSER_PLAY_URL}${escapeHtml(project.browserApp)}" target="_blank" rel="noopener noreferrer">Play in browser</a>`
    );
  }
  if (project.releaseAsset) {
    actions.push(
      `              <a class="btn btn-secondary btn-sm" href="${REPO_URL}/releases/download/${RELEASE_TAG}/${escapeHtml(project.releaseAsset)}" target="_blank" rel="noopener noreferrer" title="macOS arm64 binary from ${RELEASE_TAG}">Download binary</a>`
    );
  }
  actions.push(
    `              <a class="text-link" href="${pageUrl}">Project page →</a>`
  );
  actions.push(
    `              <a class="text-link" href="${readmeUrl}" target="_blank" rel="noopener noreferrer">README →</a>`
  );

  const search = [project.slug, project.summary, ...project.tags].join(' ').toLowerCase();
  const lines = [
    `          <article class="feature-card showcase-item" id="project-${escapeHtml(project.slug)}" data-slug="${escapeHtml(project.slug)}" data-category="${escapeHtml(category)}" data-search="${escapeHtml(search)}" data-reveal data-reveal-delay="${delay}">`,
    `            <a class="showcase-shot-link" href="${pageUrl}" aria-label="${escapeHtml(project.slug)} project page"><img class="showcase-shot" src="assets/showcase/${escapeHtml(project.screenshot)}" alt="${escapeHtml(project.screenshotAlt)}" width="${project.screenshotWidth}" height="${project.screenshotHeight}" loading="lazy"></a>`,
    '            <div class="showcase-item-meta">',
    ...project.tags.map((tag) => `              <span class="tag">${escapeHtml(tag)}</span>`),
    '            </div>',
    `            <h3><a href="${pageUrl}">${escapeHtml(project.slug)}</a></h3>`,
    `            <p>${escapeHtml(project.summary)}</p>`,
    '            <div class="showcase-item-actions">',
    ...actions,
    '            </div>'
  ];
  if (project.run) {
    lines.push(`            <code class="showcase-run">${escapeHtml(project.run)}</code>`);
  }
  lines.push('          </article>');
  return lines.join('\n');
}

function renderControls(projects) {
  const categories = categoriesOf(projects);
  const chips = [
    `            <button type="button" class="filter-chip is-active" data-category="all" aria-pressed="true">All <span class="chip-count">${projects.length}</span></button>`,
    ...categories.map(
      (category) =>
        `            <button type="button" class="filter-chip" data-category="${escapeHtml(category.name)}" aria-pressed="false">${escapeHtml(category.name)} <span class="chip-count">${category.count}</span></button>`
    )
  ];
  return [
    '        <div class="showcase-controls" data-showcase-controls>',
    '          <label class="showcase-search">',
    '            <span class="sr-only">Search apps and games</span>',
    `            <input id="showcase-search" type="search" placeholder="Search ${projects.length} apps &amp; games…" autocomplete="off" aria-controls="showcase-cards">`,
    '          </label>',
    '          <div class="showcase-filters" role="group" aria-label="Filter by category">',
    ...chips,
    '          </div>',
    `          <p class="showcase-status" id="showcase-status" role="status" aria-live="polite">Showing ${projects.length} of ${projects.length} apps &amp; games</p>`,
    '        </div>'
  ].join('\n');
}

export function renderShowcase(manifest) {
  const projects = showcaseProjects(manifest);
  const count = `${projects.length} apps &amp; games built in C+`;
  const controls = [
    '          <!-- Generated from website/showcase.projects.json by website/scripts/render-showcase.mjs. -->',
    renderControls(projects)
  ].join('\n');
  const cards = [
    '          <!-- Generated from website/showcase.projects.json by website/scripts/render-showcase.mjs. Lists only applications and games; libraries, frameworks, parsers and demos are excluded. -->',
    ...projects.map(renderCard)
  ].join('\n');
  return { count, controls, cards, projects };
}

export function replaceBetween(html, startMarker, endMarker, body) {
  const start = html.indexOf(startMarker);
  const end = html.indexOf(endMarker);
  if (start < 0 || end < 0 || end < start) {
    throw new Error(`markers not found in order: ${startMarker} ... ${endMarker}`);
  }
  const afterStart = start + startMarker.length;
  return html.slice(0, afterStart) + '\n' + body + '\n          ' + html.slice(end);
}

export function buildIndex(html, manifest) {
  const { count, controls, cards } = renderShowcase(manifest);
  let next = replaceBetween(html, MARKERS.countStart, MARKERS.countEnd, count);
  next = replaceBetween(next, MARKERS.controlsStart, MARKERS.controlsEnd, controls);
  next = replaceBetween(next, MARKERS.cardsStart, MARKERS.cardsEnd, cards);
  return next;
}

function main() {
  const check = process.argv.includes('--check');
  const manifest = loadManifest();
  const html = fs.readFileSync(indexPath, 'utf8');
  const next = buildIndex(html, manifest);
  if (check) {
    if (next !== html) {
      console.error('website/index.html is out of date with website/showcase.projects.json; run `node website/scripts/render-showcase.mjs`');
      process.exit(1);
    }
    console.log(`showcase is up to date (${showcaseProjects(manifest).length} apps and games)`);
    return;
  }
  fs.writeFileSync(indexPath, next);
  console.log(`rendered ${showcaseProjects(manifest).length} apps and games into website/index.html`);
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main();
}

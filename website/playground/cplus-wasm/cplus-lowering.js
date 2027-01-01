import { HEADER_FILES, RAW_HEADERS } from './cplus-sdk.js';

const encoder = new TextEncoder();
function allocStr(frontend, text) {
  const bytes = encoder.encode(text);
  const ptr = frontend._malloc(bytes.length + 1);
  frontend.HEAPU8.set(bytes, ptr);
  frontend.HEAPU8[ptr + bytes.length] = 0;
  return ptr;
}

function lowerText(frontend, source, filename, headerMode, strict) {
  const sp = allocStr(frontend, source);
  const fp = allocStr(frontend, filename);
  const rc = frontend._cplus_lower(sp, fp, headerMode, strict ? 1 : 0);
  const result = {
    rc: rc,
    lowered: frontend.UTF8ToString(frontend._cplus_lowered()),
    diagnostics: frontend.UTF8ToString(frontend._cplus_diagnostics()),
    classes: frontend.UTF8ToString(frontend._cplus_classes()).split('\n').filter(Boolean),
    resources: frontend.UTF8ToString(frontend._cplus_resources()).split('\n').filter(Boolean),
    errors: frontend._cplus_error_count(),
    warnings: frontend._cplus_warning_count()
  };
  frontend._free(sp);
  frontend._free(fp);
  return result;
}

function parseDiagLines(diagnostics, text, fallbackFile) {
  for (const line of text.split('\n')) {
    if (!line) continue;
    const parts = line.split('\t');
    diagnostics.push({
      level: parts[0],
      file: parts[1] || fallbackFile,
      line: Number(parts[2]) || 0,
      column: Number(parts[3]) || 0,
      message: parts[4] || '',
      help: parts[5] || ''
    });
  }
}

export function formatDiagnostics(diagnostics) {
  if (!diagnostics.length) return 'C+ compilation failed.';
  return diagnostics.map(function (d) {
    const loc = d.file + (d.line ? ':' + d.line + ':' + d.column : '');
    return loc + ': ' + d.level + ': ' + d.message + (d.help ? '\nhelp: ' + d.help : '');
  }).join('\n') + '\n';
}

const MAX_BRACKET_DEPTH = 256;

function locate(text, index) {
  let line = 1;
  let column = 1;
  for (let i = 0; i < index; i++) {
    if (text.charCodeAt(i) === 10) {
      line++;
      column = 1;
    } else {
      column++;
    }
  }
  return { line: line, column: column };
}

function rejectUnsupportedSource(source, sourceName) {
  const nul = source.indexOf('\0');
  if (nul !== -1) {
    const at = locate(source, nul);
    return [{
      level: 'error',
      file: sourceName,
      line: at.line,
      column: at.column,
      message: 'null character ignored [-Werror,-Wnull-character]',
      help: ''
    }];
  }
  let depth = 0;
  let mode = 'code';
  for (let i = 0; i < source.length; i++) {
    const ch = source[i];
    if (mode === 'line-comment') {
      if (ch === '\n') mode = 'code';
      continue;
    }
    if (mode === 'block-comment') {
      if (ch === '*' && source[i + 1] === '/') {
        mode = 'code';
        i++;
      }
      continue;
    }
    if (mode === 'string' || mode === 'char') {
      if (ch === '\\') {
        i++;
        continue;
      }
      if (ch === '\n') mode = 'code';
      else if ((mode === 'string' && ch === '"') || (mode === 'char' && ch === "'")) mode = 'code';
      continue;
    }
    if (ch === '/' && source[i + 1] === '/') {
      mode = 'line-comment';
      i++;
      continue;
    }
    if (ch === '/' && source[i + 1] === '*') {
      mode = 'block-comment';
      i++;
      continue;
    }
    if (ch === '"') {
      mode = 'string';
      continue;
    }
    if (ch === "'") {
      mode = 'char';
      continue;
    }
    if (ch === '(' || ch === '[' || ch === '{') {
      depth++;
      if (depth > MAX_BRACKET_DEPTH) {
        const at = locate(source, i);
        return [{
          level: 'error',
          file: sourceName,
          line: at.line,
          column: at.column,
          message: 'bracket nesting level exceeded maximum of ' + MAX_BRACKET_DEPTH,
          help: 'reduce the nesting depth; the C+ compiler limits nesting to clang\'s default of ' + MAX_BRACKET_DEPTH
        }];
      }
    } else if (ch === ')' || ch === ']' || ch === '}') {
      if (depth > 0) depth--;
    }
  }
  return [];
}

export function lowerSource(frontend, source, filename, strict) {
  const sourceName = filename || 'main.cp';
  const rejected = rejectUnsupportedSource(source, sourceName);
  if (rejected.length) {
    return { lowered: '', diagnostics: rejected, ok: false, extraFiles: {} };
  }
  const extraFiles = { ...HEADER_FILES };
  const loweredHeaders = new Map();
  const diagnostics = [];
  let failed = false;

  frontend._cplus_clear_external();

  function registerClass(name, hasCtor) {
    const ptr = allocStr(frontend, name);
    frontend._cplus_register_class(ptr, hasCtor ? 1 : 0);
    frontend._free(ptr);
  }

  function registerResource(name) {
    const ptr = allocStr(frontend, name);
    frontend._cplus_register_resource(ptr);
    frontend._free(ptr);
  }

  function lowerHeader(includeName) {
    if (loweredHeaders.has(includeName)) return loweredHeaders.get(includeName);
    const raw = RAW_HEADERS[includeName];
    const virtualPath = '/cplus/sdk/' + includeName.replace(/\.hp$/, '.h');
    if (raw === undefined) {
      failed = true;
      diagnostics.push({
        level: 'error',
        file: includeName,
        line: 0,
        column: 0,
        message: "cannot find C+ header '" + includeName + "'",
        help: ''
      });
      return virtualPath;
    }
    loweredHeaders.set(includeName, virtualPath);
    const expanded = expandIncludes(raw, includeName);
    const result = lowerText(frontend, expanded, includeName, 1, 0);
    parseDiagLines(diagnostics, result.diagnostics, includeName);
    for (const cls of result.classes) {
      registerClass(cls, result.lowered.includes(cls + '_ctor('));
    }
    for (const res of result.resources) registerResource(res);
    if (result.rc !== 0) failed = true;
    extraFiles[virtualPath] = result.lowered;
    return virtualPath;
  }

  function expandIncludes(text) {
    return text.split('\n').map(function (line) {
      const trimmed = line.trim();
      if (!trimmed.startsWith('#')) return line;
      const match = trimmed.match(/^#\s*include\s*([<"])([^>"]+\.hp)[>"]/);
      if (!match) return line;
      let includeName = match[2];
      if (!(includeName in RAW_HEADERS) && includeName.startsWith('cplus/')) {
        const alias = 'stdlib/' + includeName.slice('cplus/'.length);
        if (alias in RAW_HEADERS) includeName = alias;
      }
      const virtual = lowerHeader(includeName);
      const delimiter = match[1] === '<' ? '>' : '"';
      return line.replace(match[1] + match[2] + delimiter, '"' + virtual + '"');
    }).join('\n');
  }

  const expanded = expandIncludes(source);
  const result = lowerText(frontend, expanded, sourceName, 0, strict);
  parseDiagLines(diagnostics, result.diagnostics, sourceName);
  if (result.rc !== 0 || result.warnings > 0) failed = true;
  if (result.warnings > 0) {
    diagnostics.push({
      level: 'error',
      file: sourceName,
      line: 0,
      column: 0,
      message: result.warnings + ' C+ warning(s) treated as errors (default warning policy)',
      help: ''
    });
  }

  return { lowered: result.lowered, diagnostics: diagnostics, ok: !failed, extraFiles: extraFiles };
}

/*
 * C+ playground code visualizer.
 *
 * A small, self-contained interpreter for a C/C+ teaching subset. It parses
 * and executes the source in JavaScript and records one snapshot per executed
 * statement (source line, variables in scope, call stack, output so far).
 * It does not debug the native or WebAssembly binary: the real compiler stays
 * on Run/Compile. Programs outside the supported subset fail with an explicit
 * error instead of showing guessed state.
 *
 * Public API: window.CPlusVisualizer.visualize(source, options)
 * Result: { ok, error, steps, exitCode, output, lines }
 */
(function (root) {
  'use strict';

  var MAX_STEPS_DEFAULT = 20000;
  var MAX_DEPTH_DEFAULT = 200;
  var MAX_OUTPUT = 200000;
  var MAX_ARRAY_SIZE = 100000;

  function VizError(type, message, line) {
    this.name = 'VizError';
    this.type = type;
    this.message = message;
    this.line = line || 0;
  }
  VizError.prototype = Object.create(Error.prototype);
  VizError.prototype.constructor = VizError;

  function syntaxError(message, line) {
    return new VizError('syntax', message, line);
  }
  function unsupportedError(message, line) {
    return new VizError('unsupported', message, line);
  }
  function runtimeError(message, line) {
    return new VizError('runtime', message, line);
  }
  function limitError(message, line) {
    return new VizError('limit', message, line);
  }

  // ---------------------------------------------------------------------------
  // Preprocessor: only #include (ignored) and object-like #define (expanded by
  // the lexer) are supported. Everything else is reported as unsupported.
  // ---------------------------------------------------------------------------

  function preprocess(source) {
    var rawLines = String(source).replace(/\r\n?/g, '\n').split('\n');
    var macros = Object.create(null);
    var out = [];
    for (var i = 0; i < rawLines.length; i++) {
      var raw = rawLines[i];
      var trimmed = raw.trim();
      if (trimmed.charAt(0) !== '#') {
        out.push(raw);
        continue;
      }
      var lineNo = i + 1;
      if (/^#\s*include\b/.test(trimmed)) {
        out.push('');
        continue;
      }
      var defineMatch = /^#\s*define\s+([A-Za-z_]\w*)(.*)$/.exec(trimmed);
      if (defineMatch) {
        var rest = defineMatch[2];
        if (rest.charAt(0) === '(') {
          throw unsupportedError('function-like #define macros are not supported by the visualizer', lineNo);
        }
        if (/\\\s*$/.test(rest)) {
          throw unsupportedError('multi-line #define macros are not supported by the visualizer', lineNo);
        }
        macros[defineMatch[1]] = rest.trim();
        out.push('');
        continue;
      }
      var directive = /^#\s*(\w+)/.exec(trimmed);
      throw unsupportedError(
        'preprocessor directive #' + (directive ? directive[1] : '') + ' is not supported by the visualizer',
        lineNo
      );
    }
    return { text: out.join('\n'), macros: macros };
  }

  // ---------------------------------------------------------------------------
  // Lexer
  // ---------------------------------------------------------------------------

  var MULTI_OPS = [
    '<<=', '>>=', '...', '++', '--', '==', '!=', '<=', '>=', '&&', '||',
    '+=', '-=', '*=', '/=', '%=', '<<', '>>', '->', '::'
  ];
  var SINGLE_OPS = '+-*/%=<>!&|^~?:;,.()[]{}';

  function decodeEscape(text, i, line) {
    if (i >= text.length) {
      throw syntaxError('unterminated escape sequence', line);
    }
    var c = text.charAt(i);
    var simple = {
      n: 10, t: 9, r: 13, '0': 0, '\\': 92, "'": 39, '"': 34,
      a: 7, b: 8, f: 12, v: 11, '?': 63
    };
    if (Object.prototype.hasOwnProperty.call(simple, c)) {
      return { value: simple[c], next: i + 1 };
    }
    if (c === 'x') {
      var j = i + 1;
      var hex = '';
      while (j < text.length && /[0-9a-fA-F]/.test(text.charAt(j))) {
        hex += text.charAt(j);
        j++;
      }
      if (!hex) {
        throw syntaxError('invalid \\x escape sequence', line);
      }
      return { value: parseInt(hex, 16) & 0xff, next: j };
    }
    if (/[0-7]/.test(c)) {
      var oct = c;
      var k = i + 1;
      while (k < text.length && oct.length < 3 && /[0-7]/.test(text.charAt(k))) {
        oct += text.charAt(k);
        k++;
      }
      return { value: parseInt(oct, 8) & 0xff, next: k };
    }
    return { value: c.charCodeAt(0), next: i + 1 };
  }

  function Lexer(text, macros, expanding) {
    this.text = text;
    this.macros = macros || Object.create(null);
    this.expanding = expanding || Object.create(null);
    this.pos = 0;
    this.line = 1;
    this.tokens = [];
  }

  Lexer.prototype.push = function (token) {
    token.line = this.line;
    this.tokens.push(token);
  };

  Lexer.prototype.readQuoted = function (quote, startLine) {
    this.pos++;
    var out = '';
    while (this.pos < this.text.length) {
      var c = this.text.charAt(this.pos);
      if (c === quote) {
        this.pos++;
        return out;
      }
      if (c === '\n') {
        throw syntaxError('unterminated literal', startLine);
      }
      if (c === '\\') {
        var esc = decodeEscape(this.text, this.pos + 1, startLine);
        out += String.fromCharCode(esc.value);
        this.pos = esc.next;
        continue;
      }
      out += c;
      this.pos++;
    }
    throw syntaxError('unterminated literal', startLine);
  };

  Lexer.prototype.run = function () {
    var text = this.text;
    while (this.pos < text.length) {
      var ch = text.charAt(this.pos);
      if (ch === '\n') {
        this.line++;
        this.pos++;
        continue;
      }
      if (ch === ' ' || ch === '\t' || ch === '\r' || ch === '\f' || ch === '\v') {
        this.pos++;
        continue;
      }
      if (ch === '/' && text.charAt(this.pos + 1) === '/') {
        this.pos += 2;
        while (this.pos < text.length && text.charAt(this.pos) !== '\n') {
          this.pos++;
        }
        continue;
      }
      if (ch === '/' && text.charAt(this.pos + 1) === '*') {
        var commentLine = this.line;
        this.pos += 2;
        var closed = false;
        while (this.pos < text.length) {
          if (text.charAt(this.pos) === '*' && text.charAt(this.pos + 1) === '/') {
            this.pos += 2;
            closed = true;
            break;
          }
          if (text.charAt(this.pos) === '\n') {
            this.line++;
          }
          this.pos++;
        }
        if (!closed) {
          throw syntaxError('unterminated block comment', commentLine);
        }
        continue;
      }
      if (ch === '"') {
        var stringLine = this.line;
        var value = this.readQuoted('"', stringLine);
        this.push({ type: 'string', value: value });
        continue;
      }
      if (ch === "'") {
        var charLine = this.line;
        var chValue = this.readQuoted("'", charLine);
        if (chValue.length !== 1) {
          throw syntaxError(
            "'" + chValue + "' is not a supported single character literal (multi-character literals are not supported)",
            charLine
          );
        }
        this.push({ type: 'char', value: chValue.charCodeAt(0) });
        continue;
      }
      if (/[A-Za-z_]/.test(ch)) {
        var start = this.pos;
        this.pos++;
        while (this.pos < text.length && /[A-Za-z0-9_]/.test(text.charAt(this.pos))) {
          this.pos++;
        }
        var name = text.slice(start, this.pos);
        var identLine = this.line;
        if (Object.prototype.hasOwnProperty.call(this.macros, name)) {
          if (this.expanding[name]) {
            throw syntaxError("recursive macro '" + name + "'", identLine);
          }
          var nextExpanding = Object.create(null);
          for (var key in this.expanding) {
            nextExpanding[key] = this.expanding[key];
          }
          nextExpanding[name] = true;
          var sub = new Lexer(this.macros[name], this.macros, nextExpanding).run();
          for (var s = 0; s < sub.length; s++) {
            if (sub[s].type === 'eof') {
              continue;
            }
            sub[s].line = identLine;
            this.tokens.push(sub[s]);
          }
          continue;
        }
        this.push({ type: 'ident', value: name });
        continue;
      }
      if (/[0-9]/.test(ch) || (ch === '.' && /[0-9]/.test(text.charAt(this.pos + 1)))) {
        var rest = text.slice(this.pos);
        var match = /^(0[xX][0-9a-fA-F]+|0[bB][01]+|(?:\d+\.\d*|\.\d+|\d+)(?:[eE][+-]?\d+)?)([uUlLfF]*)/.exec(rest);
        if (!match) {
          throw syntaxError('invalid numeric literal', this.line);
        }
        var numStr = match[1];
        var suffix = match[2] || '';
        var numberLine = this.line;
        var isFloat = /[.eE]/.test(numStr) || /[fF]/.test(suffix);
        var numberValue;
        if (/^0[xX]/.test(numStr)) {
          numberValue = parseInt(numStr.slice(2), 16);
        } else if (/^0[bB]/.test(numStr)) {
          numberValue = parseInt(numStr.slice(2), 2);
        } else if (isFloat) {
          numberValue = parseFloat(numStr);
        } else if (/^0[0-7]+$/.test(numStr)) {
          numberValue = parseInt(numStr, 8);
        } else {
          numberValue = parseInt(numStr, 10);
        }
        this.pos += match[0].length;
        this.push({ type: 'number', value: numberValue, isFloat: isFloat, line: numberLine });
        continue;
      }
      var op = null;
      for (var m = 0; m < MULTI_OPS.length; m++) {
        if (text.substr(this.pos, MULTI_OPS[m].length) === MULTI_OPS[m]) {
          op = MULTI_OPS[m];
          break;
        }
      }
      if (!op && SINGLE_OPS.indexOf(ch) >= 0) {
        op = ch;
      }
      if (op) {
        this.pos += op.length;
        this.push({ type: 'punct', value: op });
        continue;
      }
      throw syntaxError("unexpected character '" + ch + "'", this.line);
    }
    this.tokens.push({ type: 'eof', value: '<eof>', line: this.line });
    return this.tokens;
  };

  // ---------------------------------------------------------------------------
  // Parser
  // ---------------------------------------------------------------------------

  var TYPE_WORDS = {
    void: true, char: true, short: true, int: true, long: true, float: true,
    double: true, bool: true, signed: true, unsigned: true,
    size_t: true, ssize_t: true, ptrdiff_t: true,
    int8_t: true, int16_t: true, int32_t: true, int64_t: true,
    uint8_t: true, uint16_t: true, uint32_t: true, uint64_t: true,
    uintptr_t: true
  };
  var QUALIFIERS = {
    const: true, static: true, register: true, extern: true, inline: true,
    volatile: true, restrict: true
  };
  var UNSUPPORTED_TYPES = {
    struct: true, union: true, enum: true, class: true, typedef: true,
    auto: true, template: true, typename: true, namespace: true, using: true,
    string: true, vector: true, array: true, map: true, set: true,
    unordered_map: true, unordered_set: true, stack: true, queue: true,
    deque: true, list: true, pair: true, optional: true, unique_ptr: true,
    shared_ptr: true, arena: true, data_stack: true, pool: true, forward: true
  };
  var UNSUPPORTED_STATEMENT_WORDS = {
    switch: true, case: true, default: true, goto: true, try: true, catch: true,
    throw: true, new: true, delete: true, operator: true
  };
  var UNSUPPORTED_VALUE_WORDS = {
    NULL: true, nullptr: true, nullptr_t: true
  };
  var CONTROL_WORDS = {
    if: true, else: true, while: true, do: true, for: true, return: true,
    break: true, continue: true, sizeof: true
  };
  var RESERVED = (function () {
    var out = Object.create(null);
    Object.keys(TYPE_WORDS).forEach(function (k) { out[k] = true; });
    Object.keys(QUALIFIERS).forEach(function (k) { out[k] = true; });
    Object.keys(UNSUPPORTED_TYPES).forEach(function (k) { out[k] = true; });
    Object.keys(UNSUPPORTED_STATEMENT_WORDS).forEach(function (k) { out[k] = true; });
    Object.keys(UNSUPPORTED_VALUE_WORDS).forEach(function (k) { out[k] = true; });
    Object.keys(CONTROL_WORDS).forEach(function (k) { out[k] = true; });
    out.true = true;
    out.false = true;
    return out;
  })();

  var BINARY_PREC = {
    '||': 1, '&&': 2, '|': 3, '^': 4, '&': 5,
    '==': 6, '!=': 6,
    '<': 7, '<=': 7, '>': 7, '>=': 7,
    '<<': 8, '>>': 8,
    '+': 9, '-': 9,
    '*': 10, '/': 10, '%': 10
  };
  var ASSIGN_OPS = {
    '=': true, '+=': true, '-=': true, '*=': true, '/=': true, '%=': true,
    '<<=': true, '>>=': true, '&=': true, '|=': true, '^=': true
  };

  function Parser(tokens, lines) {
    this.tokens = tokens;
    this.pos = 0;
    this.lines = lines;
  }

  Parser.prototype.peek = function (offset) {
    var index = this.pos + (offset || 0);
    if (index >= this.tokens.length) {
      return this.tokens[this.tokens.length - 1];
    }
    return this.tokens[index];
  };

  Parser.prototype.next = function () {
    var token = this.peek();
    if (this.pos < this.tokens.length - 1) {
      this.pos++;
    }
    return token;
  };

  Parser.prototype.atEnd = function () {
    return this.peek().type === 'eof';
  };

  Parser.prototype.checkStr = function (value, offset) {
    var token = this.peek(offset || 0);
    return token.type === 'punct' && token.value === value;
  };

  Parser.prototype.expectStr = function (value) {
    var token = this.peek();
    if (token.type !== 'punct' || token.value !== value) {
      throw syntaxError("expected '" + value + "' but found '" + token.value + "'", token.line);
    }
    return this.next();
  };

  Parser.prototype.expectIdent = function (what) {
    var token = this.peek();
    if (token.type !== 'ident') {
      throw syntaxError('expected ' + what + " but found '" + token.value + "'", token.line);
    }
    if (RESERVED[token.value]) {
      throw syntaxError("unexpected keyword '" + token.value + "' where " + what + ' was expected', token.line);
    }
    return this.next();
  };

  Parser.prototype.isTypeStartAt = function (index) {
    var token = this.peek(index);
    return token.type === 'ident' && (TYPE_WORDS[token.value] || QUALIFIERS[token.value]);
  };

  Parser.prototype.isTypeStart = function () {
    return this.isTypeStartAt(0);
  };

  Parser.prototype.parseType = function () {
    var startLine = this.peek().line;
    var words = [];
    while (true) {
      var token = this.peek();
      if (token.type !== 'ident') {
        break;
      }
      if (QUALIFIERS[token.value]) {
        this.next();
        continue;
      }
      if (UNSUPPORTED_TYPES[token.value]) {
        throw unsupportedError("'" + token.value + "' is not supported by the visualizer", token.line);
      }
      if (TYPE_WORDS[token.value]) {
        words.push(token.value);
        this.next();
        continue;
      }
      break;
    }
    if (words.length === 0) {
      throw syntaxError('expected a type name', startLine);
    }
    var pointer = 0;
    while (this.checkStr('*')) {
      this.next();
      pointer++;
    }
    if (pointer > 1 || (pointer === 1 && words.indexOf('char') < 0)) {
      throw unsupportedError(
        'pointers are not supported by the visualizer (only char * strings are supported)',
        startLine
      );
    }
    var base;
    if (words.indexOf('void') >= 0) {
      base = 'void';
    } else if (words.indexOf('double') >= 0) {
      base = 'double';
    } else if (words.indexOf('float') >= 0) {
      base = 'float';
    } else if (words.indexOf('bool') >= 0) {
      base = 'bool';
    } else if (words.indexOf('char') >= 0) {
      base = 'char';
    } else {
      var fixed = null;
      for (var i = 0; i < words.length; i++) {
        if (words[i] === 'size_t' || words[i] === 'ssize_t' || words[i] === 'ptrdiff_t' ||
            words[i] === 'uintptr_t' || /^u?int\d+_t$/.test(words[i])) {
          fixed = words[i];
          break;
        }
      }
      if (fixed) {
        base = fixed;
      } else {
        var unsigned = words.indexOf('unsigned') >= 0;
        var longs = 0;
        for (var j = 0; j < words.length; j++) {
          if (words[j] === 'long') {
            longs++;
          }
        }
        if (longs >= 2) {
          base = unsigned ? 'unsigned long long' : 'long long';
        } else if (longs === 1) {
          base = unsigned ? 'unsigned long' : 'long';
        } else if (words.indexOf('short') >= 0) {
          base = unsigned ? 'unsigned short' : 'short';
        } else if (unsigned) {
          base = 'unsigned int';
        } else {
          base = 'int';
        }
      }
    }
    return {
      base: base,
      pointer: pointer,
      display: pointer > 0 ? base + ' *' : base,
      line: startLine
    };
  };

  Parser.prototype.parseProgram = function () {
    var functions = Object.create(null);
    var prototypes = Object.create(null);
    while (!this.atEnd()) {
      if (this.checkStr(';')) {
        this.next();
        continue;
      }
      var token = this.peek();
      if (!this.isTypeStart()) {
        if (token.type === 'ident' && UNSUPPORTED_TYPES[token.value]) {
          throw unsupportedError("'" + token.value + "' is not supported by the visualizer", token.line);
        }
        throw syntaxError("unexpected token '" + token.value + "' at top level", token.line);
      }
      var type = this.parseType();
      var nameToken = this.expectIdent('function name');
      if (!this.checkStr('(')) {
        throw unsupportedError(
          'global variables are not supported by the visualizer; declare variables inside a function',
          nameToken.line
        );
      }
      if (type.pointer > 0) {
        throw unsupportedError('functions returning pointers are not supported by the visualizer', nameToken.line);
      }
      if (nameToken.value === 'main' && type.base !== 'int') {
        throw syntaxError("main must return int", nameToken.line);
      }
      var params = this.parseParams();
      if (this.checkStr(';')) {
        this.next();
        prototypes[nameToken.value] = { returnType: type, params: params, line: nameToken.line };
        continue;
      }
      if (!this.checkStr('{')) {
        throw syntaxError("expected '{' or ';' after function header", this.peek().line);
      }
      if (nameToken.value === 'main' && params.length > 0) {
        throw unsupportedError('main with parameters is not supported by the visualizer (use int main(void))', nameToken.line);
      }
      var body = this.parseBlock();
      functions[nameToken.value] = {
        name: nameToken.value,
        returnType: type,
        params: params,
        body: body,
        line: nameToken.line,
        endLine: body.endLine
      };
    }
    return { functions: functions, prototypes: prototypes };
  };

  Parser.prototype.parseParams = function () {
    this.expectStr('(');
    var params = [];
    if (this.checkStr(')')) {
      this.next();
      return params;
    }
    if (this.peek().type === 'ident' && this.peek().value === 'void' && this.checkStr(')', 1)) {
      this.next();
      this.next();
      return params;
    }
    while (true) {
      var type = this.parseType();
      if (type.base === 'void') {
        throw syntaxError('parameter cannot have type void', this.peek().line);
      }
      var nameToken = this.expectIdent('parameter name');
      var arrayDims = 0;
      while (this.checkStr('[')) {
        this.next();
        if (!this.checkStr(']')) {
          this.parseExpression();
        }
        this.expectStr(']');
        arrayDims++;
      }
      if (arrayDims > 1) {
        throw unsupportedError('multi-dimensional array parameters are not supported by the visualizer', nameToken.line);
      }
      if (arrayDims > 0 && (type.pointer > 0 || type.base === 'char')) {
        if (type.pointer > 0) {
          throw unsupportedError('pointer array parameters are not supported by the visualizer', nameToken.line);
        }
      }
      params.push({ name: nameToken.value, type: type, array: arrayDims > 0, line: nameToken.line });
      if (this.checkStr(',')) {
        this.next();
        continue;
      }
      break;
    }
    this.expectStr(')');
    return params;
  };

  Parser.prototype.parseBlock = function () {
    var open = this.expectStr('{');
    var body = [];
    while (!this.checkStr('}')) {
      if (this.atEnd()) {
        throw syntaxError("expected '}' to close block", open.line);
      }
      body.push(this.parseStatement());
    }
    var close = this.next();
    return { kind: 'block', body: body, line: open.line, endLine: close.line };
  };

  Parser.prototype.parseStatement = function () {
    var token = this.peek();
    if (this.checkStr('{')) {
      return this.parseBlock();
    }
    if (this.checkStr(';')) {
      this.next();
      return { kind: 'empty', line: token.line };
    }
    if (token.type === 'ident') {
      var word = token.value;
      if (word === 'if') {
        return this.parseIf();
      }
      if (word === 'while') {
        return this.parseWhile();
      }
      if (word === 'do') {
        return this.parseDoWhile();
      }
      if (word === 'for') {
        return this.parseFor();
      }
      if (word === 'return') {
        return this.parseReturn();
      }
      if (word === 'break' || word === 'continue') {
        this.next();
        this.expectStr(';');
        return { kind: word, line: token.line };
      }
      if (UNSUPPORTED_STATEMENT_WORDS[word]) {
        throw unsupportedError("'" + word + "' is not supported by the visualizer", token.line);
      }
      if (UNSUPPORTED_TYPES[word]) {
        throw unsupportedError("'" + word + "' is not supported by the visualizer", token.line);
      }
      if (this.checkStr(':', 1)) {
        throw unsupportedError('labels are not supported by the visualizer', token.line);
      }
    }
    if (this.isTypeStart()) {
      var decl = this.parseDeclaration();
      this.expectStr(';');
      return decl;
    }
    var expr = this.parseExpression();
    if (!this.checkStr(';')) {
      throw syntaxError("expected ';' after expression", this.peek().line);
    }
    this.next();
    return { kind: 'expr', expr: expr, line: token.line };
  };

  Parser.prototype.parseIf = function () {
    var keyword = this.next();
    this.expectStr('(');
    var test = this.parseExpression();
    this.expectStr(')');
    var thenBranch = this.parseStatement();
    var elseBranch = null;
    if (this.peek().type === 'ident' && this.peek().value === 'else') {
      this.next();
      elseBranch = this.parseStatement();
    }
    return { kind: 'if', test: test, then: thenBranch, else: elseBranch, line: keyword.line };
  };

  Parser.prototype.parseWhile = function () {
    var keyword = this.next();
    this.expectStr('(');
    var test = this.parseExpression();
    this.expectStr(')');
    var body = this.parseStatement();
    return { kind: 'while', test: test, body: body, line: keyword.line };
  };

  Parser.prototype.parseDoWhile = function () {
    var keyword = this.next();
    var body = this.parseStatement();
    var whileToken = this.peek();
    if (whileToken.type !== 'ident' || whileToken.value !== 'while') {
      throw syntaxError("expected 'while' after do body", whileToken.line);
    }
    this.next();
    this.expectStr('(');
    var test = this.parseExpression();
    this.expectStr(')');
    this.expectStr(';');
    return { kind: 'do', test: test, body: body, line: keyword.line };
  };

  Parser.prototype.parseFor = function () {
    var keyword = this.next();
    this.expectStr('(');
    var init = null;
    if (!this.checkStr(';')) {
      if (this.isTypeStart()) {
        init = this.parseDeclaration();
      } else {
        init = { kind: 'expr', expr: this.parseExpression(), line: this.peek().line };
      }
    }
    this.expectStr(';');
    var test = null;
    if (!this.checkStr(';')) {
      test = this.parseExpression();
    }
    this.expectStr(';');
    var update = null;
    if (!this.checkStr(')')) {
      update = this.parseExpression();
    }
    this.expectStr(')');
    var body = this.parseStatement();
    return { kind: 'for', init: init, test: test, update: update, body: body, line: keyword.line };
  };

  Parser.prototype.parseReturn = function () {
    var keyword = this.next();
    if (this.checkStr(';')) {
      this.next();
      return { kind: 'return', expr: null, line: keyword.line };
    }
    var expr = this.parseExpression();
    this.expectStr(';');
    return { kind: 'return', expr: expr, line: keyword.line };
  };

  Parser.prototype.parseDeclaration = function () {
    var type = this.parseType();
    var decls = [];
    while (true) {
      var nameToken = this.expectIdent('variable name');
      var dims = [];
      while (this.checkStr('[')) {
        this.next();
        if (this.checkStr(']')) {
          dims.push(null);
          this.next();
        } else {
          dims.push(this.parseExpression());
          this.expectStr(']');
        }
      }
      if (dims.length > 2) {
        throw unsupportedError('arrays with more than 2 dimensions are not supported by the visualizer', nameToken.line);
      }
      if (dims.length > 0 && type.pointer > 0) {
        throw unsupportedError('arrays of pointers are not supported by the visualizer', nameToken.line);
      }
      if (type.base === 'void') {
        throw syntaxError("variable '" + nameToken.value + "' cannot have type void", nameToken.line);
      }
      var init = null;
      if (this.checkStr('=')) {
        this.next();
        init = this.parseInitializer();
      }
      decls.push({ name: nameToken.value, dims: dims, init: init, line: nameToken.line });
      if (this.checkStr(',')) {
        this.next();
        continue;
      }
      break;
    }
    return { kind: 'decl', type: type, decls: decls, line: type.line };
  };

  Parser.prototype.parseInitializer = function () {
    var line = this.peek().line;
    if (this.checkStr('{')) {
      this.next();
      var items = [];
      while (!this.checkStr('}')) {
        items.push(this.parseInitializer());
        if (this.checkStr(',')) {
          this.next();
          continue;
        }
        break;
      }
      this.expectStr('}');
      return { kind: 'initList', items: items, line: line };
    }
    return { kind: 'initExpr', expr: this.parseAssignment(), line: line };
  };

  Parser.prototype.parseExpression = function () {
    var left = this.parseAssignment();
    while (this.checkStr(',')) {
      var comma = this.next();
      var right = this.parseAssignment();
      left = { kind: 'comma', left: left, right: right, line: comma.line };
    }
    return left;
  };

  Parser.prototype.parseAssignment = function () {
    var left = this.parseConditional();
    var token = this.peek();
    if (token.type === 'punct' && ASSIGN_OPS[token.value]) {
      this.next();
      if (left.kind !== 'ident' && left.kind !== 'index') {
        throw syntaxError("left side of '" + token.value + "' is not assignable", token.line);
      }
      var right = this.parseAssignment();
      return { kind: 'assign', op: token.value, target: left, value: right, line: token.line };
    }
    return left;
  };

  Parser.prototype.parseConditional = function () {
    var cond = this.parseBinary(1);
    if (this.checkStr('?')) {
      var question = this.next();
      var thenExpr = this.parseExpression();
      this.expectStr(':');
      var elseExpr = this.parseConditional();
      return { kind: 'ternary', cond: cond, then: thenExpr, else: elseExpr, line: question.line };
    }
    return cond;
  };

  Parser.prototype.parseBinary = function (minPrec) {
    var left = this.parseUnary();
    while (true) {
      var token = this.peek();
      if (token.type !== 'punct') {
        break;
      }
      var prec = BINARY_PREC[token.value];
      if (!prec || prec < minPrec) {
        break;
      }
      this.next();
      var right = this.parseBinary(prec + 1);
      left = { kind: 'binary', op: token.value, left: left, right: right, line: token.line };
    }
    return left;
  };

  Parser.prototype.parseUnary = function () {
    var token = this.peek();
    if (token.type === 'punct') {
      if (token.value === '-' || token.value === '+' || token.value === '!' || token.value === '~') {
        this.next();
        return { kind: 'unary', op: token.value, expr: this.parseUnary(), line: token.line };
      }
      if (token.value === '++' || token.value === '--') {
        this.next();
        var target = this.parseUnary();
        if (target.kind !== 'ident' && target.kind !== 'index') {
          throw syntaxError("operand of '" + token.value + "' is not assignable", token.line);
        }
        return { kind: 'update', op: token.value, prefix: true, target: target, line: token.line };
      }
      if (token.value === '&') {
        throw unsupportedError('address-of (&) and pointers are not supported by the visualizer', token.line);
      }
      if (token.value === '*') {
        throw unsupportedError('pointer dereference (*) is not supported by the visualizer', token.line);
      }
    }
    if (token.type === 'ident' && token.value === 'sizeof') {
      this.next();
      if (this.checkStr('(') && this.isTypeStartAt(1)) {
        this.next();
        var sizeofType = this.parseType();
        this.expectStr(')');
        return { kind: 'sizeofType', targetType: sizeofType, line: token.line };
      }
      var operand = this.parseUnary();
      while (operand.kind === 'paren') {
        operand = operand.expr;
      }
      if (operand.kind !== 'ident' && operand.kind !== 'index') {
        throw unsupportedError('sizeof is only supported for types and variables by the visualizer', token.line);
      }
      return { kind: 'sizeofExpr', expr: operand, line: token.line };
    }
    if (this.checkStr('(') && this.isTypeStartAt(1)) {
      this.next();
      var castType = this.parseType();
      this.expectStr(')');
      return { kind: 'cast', targetType: castType, expr: this.parseUnary(), line: token.line };
    }
    return this.parsePostfix();
  };

  Parser.prototype.parsePostfix = function () {
    var node = this.parsePrimary();
    while (true) {
      if (this.checkStr('(')) {
        var open = this.next();
        if (node.kind !== 'ident') {
          throw unsupportedError('calling function pointers is not supported by the visualizer', open.line);
        }
        var args = [];
        if (!this.checkStr(')')) {
          while (true) {
            args.push(this.parseAssignment());
            if (this.checkStr(',')) {
              this.next();
              continue;
            }
            break;
          }
        }
        this.expectStr(')');
        node = { kind: 'call', name: node.name, args: args, line: node.line || open.line };
        continue;
      }
      if (this.checkStr('[')) {
        var lb = this.next();
        var index = this.parseExpression();
        this.expectStr(']');
        node = { kind: 'index', target: node, index: index, line: lb.line };
        continue;
      }
      if (this.checkStr('++') || this.checkStr('--')) {
        var updateToken = this.next();
        if (node.kind !== 'ident' && node.kind !== 'index') {
          throw syntaxError("operand of '" + updateToken.value + "' is not assignable", updateToken.line);
        }
        node = { kind: 'update', op: updateToken.value, prefix: false, target: node, line: updateToken.line };
        continue;
      }
      if (this.checkStr('.') || this.checkStr('->')) {
        var memberToken = this.next();
        throw unsupportedError("member access ('" + memberToken.value + "') is not supported by the visualizer", memberToken.line);
      }
      break;
    }
    return node;
  };

  Parser.prototype.parsePrimary = function () {
    var token = this.peek();
    if (token.type === 'number') {
      this.next();
      return { kind: 'num', value: token.value, isFloat: token.isFloat, line: token.line };
    }
    if (token.type === 'string') {
      var text = token.value;
      this.next();
      while (this.peek().type === 'string') {
        text += this.next().value;
      }
      return { kind: 'str', value: text, line: token.line };
    }
    if (token.type === 'char') {
      this.next();
      return { kind: 'char', value: token.value, line: token.line };
    }
    if (token.type === 'ident') {
      if (token.value === 'true' || token.value === 'false') {
        this.next();
        return { kind: 'bool', value: token.value === 'true', line: token.line };
      }
      if (UNSUPPORTED_VALUE_WORDS[token.value]) {
        throw unsupportedError("'" + token.value + "' is not supported by the visualizer", token.line);
      }
      if (RESERVED[token.value]) {
        throw syntaxError("unexpected keyword '" + token.value + "' in expression", token.line);
      }
      this.next();
      return { kind: 'ident', name: token.value, line: token.line };
    }
    if (this.checkStr('(')) {
      this.next();
      var expr = this.parseExpression();
      this.expectStr(')');
      return { kind: 'paren', expr: expr, line: token.line };
    }
    if (this.checkStr('{')) {
      throw unsupportedError('braced initializer is not supported in this position by the visualizer', token.line);
    }
    throw syntaxError("unexpected token '" + token.value + "' in expression", token.line);
  };

  // ---------------------------------------------------------------------------
  // Runtime value helpers
  // ---------------------------------------------------------------------------

  var UNINIT = { __uninit: true };

  function makeFloat(value) {
    return { __float: true, value: value };
  }

  function isFloatValue(value) {
    return !!value && typeof value === 'object' && value.__float === true;
  }

  function isNumericValue(value) {
    return typeof value === 'number' || typeof value === 'boolean' || isFloatValue(value);
  }

  function asNumber(value, line, what) {
    if (typeof value === 'boolean') {
      return value ? 1 : 0;
    }
    if (typeof value === 'number') {
      return value;
    }
    if (isFloatValue(value)) {
      return value.value;
    }
    if (Array.isArray(value)) {
      throw runtimeError('expected a number but found an array' + (what ? ' for ' + what : ''), line);
    }
    if (typeof value === 'string') {
      throw runtimeError('expected a number but found a string' + (what ? ' for ' + what : ''), line);
    }
    throw runtimeError('expected a number' + (what ? ' for ' + what : ''), line);
  }

  function truthyValue(value) {
    if (typeof value === 'boolean') {
      return value;
    }
    if (typeof value === 'number') {
      return value !== 0;
    }
    if (isFloatValue(value)) {
      return value.value !== 0;
    }
    if (typeof value === 'string') {
      return value.length > 0;
    }
    if (Array.isArray(value)) {
      return true;
    }
    return !!value;
  }

  function isFloatType(typeName) {
    return typeName === 'float' || typeName === 'double';
  }

  function coerceForType(typeName, value, line) {
    if (typeName === 'float' || typeName === 'double') {
      return makeFloat(asNumber(value, line, typeName));
    }
    if (typeName === 'bool') {
      return truthyValue(value);
    }
    if (typeName === 'char') {
      return Math.trunc(asNumber(value, line, 'char')) & 0xff;
    }
    return Math.trunc(asNumber(value, line, typeName));
  }

  function zeroForType(typeName) {
    if (isFloatType(typeName)) {
      return makeFloat(0);
    }
    if (typeName === 'bool') {
      return false;
    }
    return 0;
  }

  function markArray(arr, elementType) {
    if (!Array.isArray(arr)) {
      return arr;
    }
    arr.__elementType = elementType;
    for (var i = 0; i < arr.length; i++) {
      if (Array.isArray(arr[i])) {
        markArray(arr[i], elementType);
      }
    }
    return arr;
  }

  function isCharArray(value) {
    return Array.isArray(value) && value.__elementType === 'char';
  }

  function quoteChar(code) {
    code = code & 0xff;
    switch (code) {
      case 0: return "'\\0'";
      case 9: return "'\\t'";
      case 10: return "'\\n'";
      case 13: return "'\\r'";
      case 92: return "'\\\\'";
      case 39: return "'\\''";
    }
    if (code >= 32 && code < 127) {
      return "'" + String.fromCharCode(code) + "'";
    }
    return "'\\x" + ('0' + code.toString(16)).slice(-2) + "'";
  }

  function quoteString(text) {
    return '"' + String(text)
      .replace(/\\/g, '\\\\')
      .replace(/"/g, '\\"')
      .replace(/\n/g, '\\n')
      .replace(/\t/g, '\\t')
      .replace(/\r/g, '\\r') + '"';
  }

  function formatFloat(value) {
    if (Number.isNaN(value)) {
      return 'nan';
    }
    if (!isFinite(value)) {
      return value > 0 ? 'inf' : '-inf';
    }
    return String(value);
  }

  function formatScalar(typeName, value) {
    if (value === UNINIT) {
      return '?';
    }
    if (typeName === 'bool') {
      return truthyValue(value) ? 'true' : 'false';
    }
    if (typeName === 'char') {
      return quoteChar(Math.trunc(asNumber(value)));
    }
    if (isFloatType(typeName) || isFloatValue(value)) {
      return formatFloat(isFloatValue(value) ? value.value : asNumber(value));
    }
    return String(Math.trunc(asNumber(value)));
  }

  function charArrayText(arr) {
    var out = '';
    for (var i = 0; i < arr.length; i++) {
      var code = arr[i];
      if (code === UNINIT) {
        return null;
      }
      if (code === 0) {
        return out;
      }
      out += String.fromCharCode(code & 0xff);
    }
    return out;
  }

  function formatArray(arr, elementType, dims, depth) {
    if (dims.length > 1 || (arr.length > 0 && Array.isArray(arr[0]))) {
      return '{' + arr.map(function (item) {
        return Array.isArray(item)
          ? formatArray(item, elementType, dims.slice(1), depth + 1)
          : formatScalar(elementType, item);
      }).join(', ') + '}';
    }
    if (elementType === 'char') {
      var text = charArrayText(arr);
      if (text !== null) {
        return quoteString(text);
      }
    }
    return '{' + arr.map(function (item) {
      return formatScalar(elementType, item);
    }).join(', ') + '}';
  }

  function displayType(variable) {
    if (variable.kind === 'string') {
      return 'char *';
    }
    if (variable.kind === 'array') {
      return variable.elementType + variable.dims.map(function (d) { return '[' + d + ']'; }).join('');
    }
    return variable.typeName;
  }

  function formatVariable(variable) {
    if (variable.kind === 'string') {
      return variable.value === UNINIT ? '?' : quoteString(variable.value);
    }
    if (variable.kind === 'array') {
      return formatArray(variable.value, variable.elementType, variable.dims, 0);
    }
    return formatScalar(variable.typeName, variable.value);
  }

  function describeValue(value) {
    if (typeof value === 'boolean') {
      return value ? 'true' : 'false';
    }
    if (typeof value === 'string') {
      return quoteString(value);
    }
    if (isFloatValue(value)) {
      return formatFloat(value.value);
    }
    if (typeof value === 'number') {
      return String(value);
    }
    if (Array.isArray(value)) {
      return '{...}';
    }
    return String(value);
  }

  // printf-style formatting for the teaching subset.
  function padText(text, flags, width, numeric, negativeZero) {
    var widthNum = width ? parseInt(width, 10) : 0;
    if (!widthNum || text.length >= widthNum) {
      return text;
    }
    var padChar = numeric && flags.indexOf('0') >= 0 && flags.indexOf('-') < 0 ? '0' : ' ';
    var padCount = widthNum - text.length;
    if (flags.indexOf('-') >= 0) {
      return text + new Array(padCount + 1).join(' ');
    }
    if (padChar === '0' && negativeZero) {
      return '-' + new Array(padCount + 1).join('0') + text.slice(1);
    }
    return new Array(padCount + 1).join(padChar) + text;
  }

  function formatIntegerArg(value, line) {
    if (typeof value === 'number') {
      return Math.trunc(value);
    }
    if (typeof value === 'boolean') {
      return value ? 1 : 0;
    }
    if (isFloatValue(value)) {
      throw runtimeError('expected an integer argument for an integer format specifier but found a floating-point value', line);
    }
    throw runtimeError('expected an integer argument for an integer format specifier', line);
  }

  function formatFloatArg(value, line) {
    if (typeof value === 'number') {
      return value;
    }
    if (typeof value === 'boolean') {
      return value ? 1 : 0;
    }
    if (isFloatValue(value)) {
      return value.value;
    }
    throw runtimeError('expected a numeric argument for a floating-point format specifier', line);
  }

  function formatPrintf(fmt, args, line) {
    var out = '';
    var argIndex = 0;
    for (var i = 0; i < fmt.length; i++) {
      var ch = fmt.charAt(i);
      if (ch !== '%') {
        out += ch;
        continue;
      }
      if (fmt.charAt(i + 1) === '%') {
        out += '%';
        i++;
        continue;
      }
      var j = i + 1;
      var flags = '';
      while (j < fmt.length && '-+ 0#'.indexOf(fmt.charAt(j)) >= 0) {
        flags += fmt.charAt(j);
        j++;
      }
      var width = '';
      while (j < fmt.length && /[0-9]/.test(fmt.charAt(j))) {
        width += fmt.charAt(j);
        j++;
      }
      var precision = null;
      if (fmt.charAt(j) === '.') {
        j++;
        var digits = '';
        while (j < fmt.length && /[0-9]/.test(fmt.charAt(j))) {
          digits += fmt.charAt(j);
          j++;
        }
        precision = digits ? parseInt(digits, 10) : 0;
      }
      while (j < fmt.length && 'hlLzjt'.indexOf(fmt.charAt(j)) >= 0) {
        j++;
      }
      if (j >= fmt.length) {
        throw runtimeError('incomplete printf format specifier', line);
      }
      var conv = fmt.charAt(j);
      i = j;
      if (argIndex >= args.length) {
        throw runtimeError("printf is missing an argument for '%" + conv + "'", line);
      }
      var arg = args[argIndex++];
      var text;
      var numeric = true;
      var negativeZero = false;
      if (conv === 'd' || conv === 'i') {
        var intValue = formatIntegerArg(arg, line);
        var negative = intValue < 0;
        var absStr = String(Math.abs(intValue));
        if (precision !== null) {
          while (absStr.length < precision) {
            absStr = '0' + absStr;
          }
        }
        if (flags.indexOf('+') >= 0 && !negative) {
          absStr = '+' + absStr;
        } else if (flags.indexOf(' ') >= 0 && !negative) {
          absStr = ' ' + absStr;
        }
        if (negative) {
          negativeZero = true;
          absStr = '-' + absStr;
        }
        text = padText(absStr, flags, width, true, negativeZero);
      } else if (conv === 'u') {
        var uValue = formatIntegerArg(arg, line);
        if (uValue < 0) {
          uValue = uValue >>> 0;
        }
        text = padText(String(uValue), flags, width, true, false);
      } else if (conv === 'x' || conv === 'X') {
        var xValue = formatIntegerArg(arg, line);
        if (xValue < 0) {
          xValue = xValue >>> 0;
        }
        text = padText(xValue.toString(16), flags, width, true, false);
        if (conv === 'X') {
          text = text.toUpperCase();
        }
        if (flags.indexOf('#') >= 0 && xValue !== 0) {
          text = (conv === 'X' ? '0X' : '0x') + text;
        }
      } else if (conv === 'o') {
        var oValue = formatIntegerArg(arg, line);
        if (oValue < 0) {
          oValue = oValue >>> 0;
        }
        text = padText(oValue.toString(8), flags, width, true, false);
      } else if (conv === 'f' || conv === 'F') {
        var fValue = formatFloatArg(arg, line);
        var fPrec = precision === null ? 6 : precision;
        if (!isFinite(fValue)) {
          text = Number.isNaN(fValue) ? 'nan' : (fValue > 0 ? 'inf' : '-inf');
        } else {
          text = fValue.toFixed(fPrec);
        }
        if (flags.indexOf('+') >= 0 && fValue >= 0) {
          text = '+' + text;
        }
        text = padText(text, flags, width, true, false);
      } else if (conv === 'e' || conv === 'E') {
        var eValue = formatFloatArg(arg, line);
        var ePrec = precision === null ? 6 : precision;
        if (!isFinite(eValue)) {
          text = Number.isNaN(eValue) ? 'nan' : (eValue > 0 ? 'inf' : '-inf');
        } else {
          text = eValue.toExponential(ePrec);
          text = text.replace(/e([+-])(\d)$/, 'e$10$2');
          if (conv === 'E') {
            text = text.toUpperCase();
          }
        }
        text = padText(text, flags, width, true, false);
      } else if (conv === 'g' || conv === 'G') {
        var gValue = formatFloatArg(arg, line);
        var gPrec = precision === null ? 6 : Math.max(1, precision);
        text = String(parseFloat(gValue.toPrecision(gPrec)));
        if (conv === 'G') {
          text = text.toUpperCase();
        }
        text = padText(text, flags, width, true, false);
      } else if (conv === 'c') {
        var cText;
        if (typeof arg === 'number') {
          cText = String.fromCharCode(arg & 0xff);
        } else if (typeof arg === 'boolean') {
          cText = String.fromCharCode(arg ? 1 : 0);
        } else if (isFloatValue(arg)) {
          cText = String.fromCharCode(Math.trunc(arg.value) & 0xff);
        } else if (typeof arg === 'string' && arg.length > 0) {
          cText = arg.charAt(0);
        } else {
          throw runtimeError("printf '%c' expects a character argument", line);
        }
        numeric = false;
        text = padText(cText, flags, width, false, false);
      } else if (conv === 's') {
        if (typeof arg === 'string') {
          text = arg;
        } else if (isCharArray(arg)) {
          var strText = charArrayText(arg);
          if (strText === null) {
            throw runtimeError("printf '%s' read an uninitialized character array", line);
          }
          text = strText;
        } else {
          throw runtimeError("printf '%s' expects a string or char array", line);
        }
        if (precision !== null) {
          text = text.slice(0, precision);
        }
        numeric = false;
        text = padText(text, flags, width, false, false);
      } else {
        throw runtimeError("printf conversion '%" + conv + "' is not supported by the visualizer", line);
      }
      out += text;
    }
    return out;
  }

  function formatCplusPrint(fmt, args, line) {
    if (typeof fmt !== 'string') {
      throw runtimeError('the first argument to print/println must be a format string', line);
    }
    var parts = fmt.split('{}');
    if (parts.length - 1 !== args.length) {
      throw runtimeError(
        'print/println expects ' + (parts.length - 1) + " {} placeholder(s) but got " + args.length +
        ' argument(s); use printf for mixed formatting',
        line
      );
    }
    var out = parts[0];
    for (var i = 0; i < args.length; i++) {
      var value = args[i];
      if (typeof value === 'string') {
        out += value;
      } else if (isCharArray(value)) {
        var arrayText = charArrayText(value);
        out += arrayText !== null ? arrayText : '{...}';
      } else if (Array.isArray(value)) {
        out += '{...}';
      } else if (typeof value === 'boolean') {
        out += value ? 'true' : 'false';
      } else if (isFloatValue(value)) {
        out += formatFloat(value.value);
      } else if (typeof value === 'number') {
        out += String(value);
      } else {
        out += '?';
      }
      out += parts[i + 1];
    }
    return out;
  }

  // ---------------------------------------------------------------------------
  // Interpreter
  // ---------------------------------------------------------------------------

  function Scope() {
    this.vars = Object.create(null);
    this.order = [];
  }

  Scope.prototype.has = function (name) {
    return Object.prototype.hasOwnProperty.call(this.vars, name);
  };

  Scope.prototype.set = function (name, variable) {
    if (!this.has(name)) {
      this.order.push(name);
    }
    this.vars[name] = variable;
  };

  function Frame(name, func, line) {
    this.name = name;
    this.func = func;
    this.line = line || 0;
    this.scopes = [new Scope()];
    this.argOrder = [];
  }

  function ReturnSignal(value) {
    this.value = value;
  }
  function BreakSignal() {}
  function ContinueSignal() {}

  function cleanLineSnippet(lines, lineNumber) {
    var text = (lines[lineNumber - 1] || '').trim().replace(/\s+/g, ' ');
    if (text.length > 100) {
      text = text.slice(0, 97) + '...';
    }
    return text;
  }

  function Interpreter(lines, options, program) {
    this.lines = lines;
    this.functions = program.functions;
    this.prototypes = program.prototypes;
    this.maxSteps = options.maxSteps || MAX_STEPS_DEFAULT;
    this.maxDepth = options.maxDepth || MAX_DEPTH_DEFAULT;
    this.steps = [];
    this.output = '';
    this.lastOutputLength = 0;
    this.stack = [];
    this.exitCode = null;
    this.loopDepth = 0;
  }

  Interpreter.prototype.lookupVar = function (frame, name) {
    for (var i = frame.scopes.length - 1; i >= 0; i--) {
      if (frame.scopes[i].has(name)) {
        return frame.scopes[i].vars[name];
      }
    }
    return null;
  };

  Interpreter.prototype.emit = function (text, line) {
    this.output += text;
    if (this.output.length > MAX_OUTPUT) {
      throw limitError('output limit of ' + MAX_OUTPUT + ' characters reached', line);
    }
  };

  Interpreter.prototype.record = function (event, line, description) {
    if (this.steps.length >= this.maxSteps) {
      throw limitError(
        'step limit of ' + this.maxSteps + ' reached; the program may be too large or stuck in a long loop',
        line
      );
    }
    var chunk = this.output.slice(this.lastOutputLength);
    this.lastOutputLength = this.output.length;
    var desc = description || cleanLineSnippet(this.lines, line);
    if (desc.length > 140) {
      desc = desc.slice(0, 137) + '...';
    }
    this.steps.push({
      index: this.steps.length,
      line: line,
      event: event,
      description: desc,
      output: this.output,
      outputChunk: chunk,
      stack: this.snapshotStack()
    });
  };

  function varSnapshot(variable) {
    return {
      name: variable.name,
      type: displayType(variable),
      value: formatVariable(variable)
    };
  }

  Interpreter.prototype.snapshotFrame = function (frame) {
    var args = [];
    for (var i = 0; i < frame.argOrder.length; i++) {
      var argVar = this.lookupVar(frame, frame.argOrder[i]);
      if (argVar) {
        args.push(varSnapshot(argVar));
      }
    }
    var localMap = new Map();
    for (var s = 0; s < frame.scopes.length; s++) {
      var scope = frame.scopes[s];
      for (var o = 0; o < scope.order.length; o++) {
        var name = scope.order[o];
        var variable = scope.vars[name];
        if (variable.isArg) {
          continue;
        }
        if (localMap.has(name)) {
          localMap.delete(name);
        }
        localMap.set(name, variable);
      }
    }
    var locals = [];
    localMap.forEach(function (variable) {
      locals.push(varSnapshot(variable));
    });
    return {
      name: frame.name,
      line: frame.line,
      args: args,
      locals: locals
    };
  };

  Interpreter.prototype.snapshotStack = function () {
    var out = [];
    for (var i = 0; i < this.stack.length; i++) {
      out.push(this.snapshotFrame(this.stack[i]));
    }
    return out;
  };

  Interpreter.prototype.sizeOfType = function (type) {
    var sizes = {
      char: 1, short: 2, int: 4, long: 8, 'long long': 8,
      'unsigned short': 2, 'unsigned int': 4, 'unsigned long': 8,
      'unsigned long long': 8, float: 4, double: 8, bool: 1,
      size_t: 8, ssize_t: 8, ptrdiff_t: 8, uintptr_t: 8,
      int8_t: 1, int16_t: 2, int32_t: 4, int64_t: 8,
      uint8_t: 1, uint16_t: 2, uint32_t: 4, uint64_t: 8
    };
    if (type.pointer > 0) {
      return 8;
    }
    var size = sizes[type.base];
    if (size === undefined) {
      throw runtimeError("sizeof is not supported for type '" + type.base + "'", type.line);
    }
    return size;
  };

  Interpreter.prototype.sizeOfVariable = function (variable) {
    if (variable.kind === 'string') {
      return 8;
    }
    if (variable.kind === 'array') {
      var per = this.sizeOfType({ base: variable.elementType, pointer: 0, line: 0 });
      var count = 1;
      for (var i = 0; i < variable.dims.length; i++) {
        count *= variable.dims[i];
      }
      return per * count;
    }
    return this.sizeOfType({ base: variable.typeName, pointer: 0, line: 0 });
  };

  Interpreter.prototype.declare = function (declStmt, frame, emitStep) {
    var type = declStmt.type;
    for (var di = 0; di < declStmt.decls.length; di++) {
      var declarator = declStmt.decls[di];
      var topScope = frame.scopes[frame.scopes.length - 1];
      if (topScope.has(declarator.name)) {
        throw runtimeError("redeclaration of variable '" + declarator.name + "'", declarator.line);
      }
      var variable;
      if (declarator.dims.length > 0) {
        variable = this.buildArrayVariable(declarator, type, frame);
      } else if (type.pointer > 0) {
        variable = {
          name: declarator.name,
          kind: 'string',
          typeName: 'char *',
          value: UNINIT,
          isArg: false
        };
        if (declarator.init) {
          var strValue = this.evalInitializerValue(declarator.init, frame, declarator.line);
          if (isCharArray(strValue)) {
            var converted = charArrayText(strValue);
            if (converted === null) {
              throw runtimeError("uninitialized char array cannot initialize '" + declarator.name + "'", declarator.line);
            }
            strValue = converted;
          }
          if (typeof strValue !== 'string') {
            throw runtimeError(
              "char * variable '" + declarator.name + "' must be initialized with a string literal or char array",
              declarator.line
            );
          }
          variable.value = strValue;
        }
      } else {
        variable = {
          name: declarator.name,
          kind: 'scalar',
          typeName: type.base,
          value: UNINIT,
          isArg: false
        };
        if (declarator.init) {
          var initValue = this.evalInitializerValue(declarator.init, frame, declarator.line);
          variable.value = coerceForType(type.base, initValue, declarator.line);
        }
      }
      topScope.set(declarator.name, variable);
    }
    if (emitStep) {
      this.record('line', declStmt.line);
    }
  };

  Interpreter.prototype.evalInitializerValue = function (init, frame, line) {
    if (init.kind === 'initList') {
      throw runtimeError('braced initializer is only valid for arrays', line);
    }
    return this.evalExpr(init.expr, frame);
  };

  Interpreter.prototype.evalDimension = function (dimExpr, frame, line) {
    if (dimExpr === null) {
      return null;
    }
    var n = this.evalExpr(dimExpr, frame);
    n = asNumber(n, dimExpr.line || line, 'array size');
    if (!isFinite(n) || Math.trunc(n) !== n || n < 0) {
      throw runtimeError('array size must be a non-negative integer', dimExpr.line || line);
    }
    if (n > MAX_ARRAY_SIZE) {
      throw runtimeError('array size ' + n + ' is too large for the visualizer', dimExpr.line || line);
    }
    return n;
  };

  Interpreter.prototype.buildArrayVariable = function (declarator, type, frame) {
    var elementType = type.base;
    var sizes = [];
    var i;
    for (i = 0; i < declarator.dims.length; i++) {
      if (declarator.dims[i] === null && i > 0) {
        throw unsupportedError('only the first array dimension may be omitted by the visualizer', declarator.line);
      }
      sizes.push(this.evalDimension(declarator.dims[i], frame, declarator.line));
    }
    var init = declarator.init;
    var initListValues = null;
    var stringInit = null;
    if (init) {
      if (init.kind === 'initList') {
        initListValues = [];
        collectInitializerValues(this, init, frame, function (value) {
          initListValues.push(coerceForType(elementType, value, declarator.line));
        });
      } else {
        var raw = this.evalExpr(init.expr, frame);
        if (elementType === 'char' && typeof raw === 'string') {
          stringInit = raw;
        } else if (isCharArray(raw) && elementType === 'char') {
          var text = charArrayText(raw);
          if (text === null) {
            throw runtimeError("uninitialized char array cannot initialize '" + declarator.name + "'", declarator.line);
          }
          stringInit = text;
        } else {
          throw runtimeError("array '" + declarator.name + "' must be initialized with a braced list" +
            (elementType === 'char' ? ' or a string literal' : ''), declarator.line);
        }
      }
    }

    if (sizes[0] === null) {
      if (stringInit !== null) {
        sizes[0] = stringInit.length + 1;
      } else if (initListValues !== null) {
        if (sizes.length === 1) {
          sizes[0] = initListValues.length;
        } else {
          sizes[0] = init.items.length;
        }
      } else {
        throw syntaxError("array '" + declarator.name + "' needs a size or an initializer", declarator.line);
      }
      if (sizes[0] > MAX_ARRAY_SIZE) {
        throw runtimeError('array size ' + sizes[0] + ' is too large for the visualizer', declarator.line);
      }
    }

    var total = 1;
    for (i = 0; i < sizes.length; i++) {
      if (sizes[i] < 0 || sizes[i] > MAX_ARRAY_SIZE) {
        throw runtimeError('array size ' + sizes[i] + ' is too large for the visualizer', declarator.line);
      }
      total *= sizes[i];
    }
    if (total > MAX_ARRAY_SIZE) {
      throw runtimeError('array of ' + total + ' elements is too large for the visualizer', declarator.line);
    }

    var flat = new Array(total);
    if (!init) {
      for (i = 0; i < total; i++) {
        flat[i] = UNINIT;
      }
    } else if (stringInit !== null) {
      if (stringInit.length > sizes[0]) {
        throw runtimeError(
          "string literal of length " + stringInit.length + " is too long for char array '" + declarator.name + "' of size " + sizes[0],
          declarator.line
        );
      }
      for (i = 0; i < total; i++) {
        flat[i] = 0;
      }
      for (i = 0; i < stringInit.length; i++) {
        flat[i] = stringInit.charCodeAt(i) & 0xff;
      }
    } else {
      // C zero-fills the remainder of an aggregate initializer.
      for (i = 0; i < total; i++) {
        flat[i] = zeroForType(elementType);
      }
      if (initListValues.length > total) {
        throw runtimeError("too many initializers for array '" + declarator.name + "'", declarator.line);
      }
      for (i = 0; i < initListValues.length; i++) {
        flat[i] = initListValues[i];
      }
    }

    var shape = reshapeFlat(flat, sizes, elementType);
    return {
      name: declarator.name,
      kind: 'array',
      elementType: elementType,
      dims: sizes,
      value: shape,
      isArg: false
    };
  };

  function reshapeFlat(flat, sizes, elementType) {
    var cursor = { value: 0 };
    return markArray(reshapeCursor(flat, sizes, 0, cursor), elementType);
  }

  function reshapeCursor(flat, sizes, depth, cursor) {
    var result = [];
    var count = sizes[depth];
    for (var i = 0; i < count; i++) {
      if (depth === sizes.length - 1) {
        result.push(flat[cursor.value]);
        cursor.value++;
      } else {
        result.push(reshapeCursor(flat, sizes, depth + 1, cursor));
      }
    }
    return result;
  }

  function collectInitializerValues(interp, init, frame, push) {
    if (init.kind === 'initList') {
      for (var i = 0; i < init.items.length; i++) {
        collectInitializerValues(interp, init.items[i], frame, push);
      }
      return;
    }
    push(interp.evalExpr(init.expr, frame));
  }

  Interpreter.prototype.executeBlock = function (block, frame) {
    frame.scopes.push(new Scope());
    try {
      for (var i = 0; i < block.body.length; i++) {
        this.execStatement(block.body[i], frame);
      }
    } finally {
      frame.scopes.pop();
    }
  };

  Interpreter.prototype.execStatement = function (stmt, frame) {
    frame.line = stmt.line;
    switch (stmt.kind) {
      case 'empty':
        return;
      case 'block':
        this.executeBlock(stmt, frame);
        return;
      case 'decl':
        this.declare(stmt, frame, true);
        return;
      case 'expr':
        this.evalExpr(stmt.expr, frame);
        this.record('line', stmt.line);
        return;
      case 'if': {
        var cond = truthyValue(this.evalExpr(stmt.test, frame));
        this.record('line', stmt.line, cleanLineSnippet(this.lines, stmt.line) + ' → ' + (cond ? 'true' : 'false'));
        if (cond) {
          this.execStatement(stmt.then, frame);
        } else if (stmt.else) {
          this.execStatement(stmt.else, frame);
        }
        return;
      }
      case 'while': {
        this.loopDepth++;
        try {
          while (true) {
            var whileCond = truthyValue(this.evalExpr(stmt.test, frame));
            frame.line = stmt.line;
            this.record('line', stmt.line, cleanLineSnippet(this.lines, stmt.line) + ' → ' + (whileCond ? 'true' : 'false'));
            if (!whileCond) {
              break;
            }
            try {
              this.execStatement(stmt.body, frame);
            } catch (signal) {
              if (signal instanceof BreakSignal) {
                break;
              }
              if (signal instanceof ContinueSignal) {
                continue;
              }
              throw signal;
            }
          }
        } finally {
          this.loopDepth--;
        }
        return;
      }
      case 'do': {
        this.loopDepth++;
        try {
          while (true) {
            var doContinue = false;
            try {
              this.execStatement(stmt.body, frame);
            } catch (signal) {
              if (signal instanceof BreakSignal) {
                break;
              }
              if (signal instanceof ContinueSignal) {
                doContinue = true;
              } else {
                throw signal;
              }
            }
            if (!doContinue) {
              // Continue in do-while still evaluates the condition.
            }
            var doCond = truthyValue(this.evalExpr(stmt.test, frame));
            frame.line = stmt.line;
            this.record('line', stmt.line, cleanLineSnippet(this.lines, stmt.line) + ' → ' + (doCond ? 'true' : 'false'));
            if (!doCond) {
              break;
            }
          }
        } finally {
          this.loopDepth--;
        }
        return;
      }
      case 'for': {
        frame.scopes.push(new Scope());
        this.loopDepth++;
        try {
          if (stmt.init) {
            if (stmt.init.kind === 'decl') {
              this.declare(stmt.init, frame, false);
            } else {
              this.evalExpr(stmt.init.expr, frame);
            }
          }
          frame.line = stmt.line;
          this.record('line', stmt.line, 'for loop start: ' + cleanLineSnippet(this.lines, stmt.line));
          while (true) {
            var forCond = stmt.test ? truthyValue(this.evalExpr(stmt.test, frame)) : true;
            frame.line = stmt.line;
            this.record('line', stmt.line, 'for condition → ' + (forCond ? 'true' : 'false'));
            if (!forCond) {
              break;
            }
            try {
              this.execStatement(stmt.body, frame);
            } catch (signal) {
              if (signal instanceof BreakSignal) {
                break;
              }
              if (!(signal instanceof ContinueSignal)) {
                throw signal;
              }
            }
            if (stmt.update) {
              this.evalExpr(stmt.update, frame);
            }
          }
        } finally {
          this.loopDepth--;
          frame.scopes.pop();
        }
        return;
      }
      case 'break':
        if (this.loopDepth <= 0) {
          throw runtimeError("'break' is not inside a loop", stmt.line);
        }
        this.record('line', stmt.line);
        throw new BreakSignal();
      case 'continue':
        if (this.loopDepth <= 0) {
          throw runtimeError("'continue' is not inside a loop", stmt.line);
        }
        this.record('line', stmt.line);
        throw new ContinueSignal();
      case 'return': {
        var value;
        if (stmt.expr) {
          value = this.evalExpr(stmt.expr, frame);
        }
        this.record('line', stmt.line);
        throw new ReturnSignal(value);
      }
      default:
        throw runtimeError("unsupported statement '" + stmt.kind + "'", stmt.line);
    }
  };

  Interpreter.prototype.readIndexValue = function (node, frame) {
    var idxValue = this.evalExpr(node.index, frame);
    var idx = asNumber(idxValue, node.index.line || node.line, 'array index');
    if (Math.trunc(idx) !== idx) {
      throw runtimeError('array index must be an integer', node.line);
    }
    return { index: idx };
  };

  Interpreter.prototype.resolveIndexTarget = function (node, frame) {
    if (node.kind === 'ident') {
      var variable = this.lookupVar(frame, node.name);
      if (!variable) {
        throw runtimeError("variable '" + node.name + "' is not declared", node.line);
      }
      if (variable.kind === 'string') {
        if (variable.value === UNINIT) {
          throw runtimeError("reading uninitialized variable '" + variable.name + "'", node.line);
        }
        var str = variable.value;
        return {
          label: variable.name,
          length: str.length,
          elementType: 'char',
          dims: [str.length],
          isString: true,
          variable: variable,
          get: function (i) {
            return str.charCodeAt(i);
          },
          set: function () {
            throw runtimeError("characters of char * string '" + variable.name + "' cannot be assigned (use a char array)", node.line);
          }
        };
      }
      if (variable.kind !== 'array') {
        throw runtimeError("subscripted value '" + variable.name + "' is not an array", node.line);
      }
      return makeArrayContainer(variable.value, variable.elementType, variable.dims, variable.name, variable, node.line);
    }
    if (node.kind === 'index') {
      var parent = this.resolveIndexTarget(node.target, frame);
      var idxInfo = this.readIndexValue(node, frame);
      if (idxInfo.index < 0 || idxInfo.index >= parent.length) {
        throw runtimeError(
          'array index ' + idxInfo.index + ' is out of bounds for ' + parent.label + ' (size ' + parent.length + ')',
          node.line
        );
      }
      var child = parent.get(idxInfo.index);
      if (!Array.isArray(child)) {
        throw runtimeError("subscripted value '" + parent.label + '[' + idxInfo.index + "]' is not an array", node.line);
      }
      var remainingDims = parent.dims.length > 1 ? parent.dims.slice(1) : [child.length];
      return makeArrayContainer(
        child,
        parent.elementType,
        remainingDims,
        parent.label + '[' + idxInfo.index + ']',
        parent.variable || null,
        node.line
      );
    }
    throw runtimeError('subscripted value is not an array', node.line);
  };

  function makeArrayContainer(arr, elementType, dims, label, variable, line) {
    return {
      label: label,
      length: arr.length,
      elementType: elementType,
      dims: dims,
      variable: variable,
      get: function (i) {
        return arr[i];
      },
      set: function (i, value) {
        arr[i] = coerceForType(elementType, value, line);
      }
    };
  }

  Interpreter.prototype.resolveRef = function (node, frame) {
    if (node.kind === 'ident') {
      var variable = this.lookupVar(frame, node.name);
      if (!variable) {
        throw runtimeError("variable '" + node.name + "' is not declared", node.line);
      }
      return {
        variable: variable,
        typeName: variable.kind === 'array' ? variable.elementType : variable.typeName,
        get: function () {
          if (variable.kind === 'array') {
            return variable.value;
          }
          if (variable.value === UNINIT) {
            throw runtimeError("reading uninitialized variable '" + variable.name + "'", node.line);
          }
          return variable.value;
        },
        set: function (value) {
          if (variable.kind === 'string') {
            if (typeof value === 'string') {
              variable.value = value;
              return value;
            }
            if (isCharArray(value)) {
              var text = charArrayText(value);
              if (text !== null) {
                variable.value = text;
                return text;
              }
            }
            throw runtimeError(
              "char * variable '" + variable.name + "' can only be assigned a string",
              node.line
            );
          }
          if (variable.kind === 'array') {
            throw runtimeError(
              "whole array '" + variable.name + "' cannot be assigned; assign elements instead",
              node.line
            );
          }
          variable.value = coerceForType(variable.typeName, value, node.line);
          return variable.value;
        }
      };
    }
    if (node.kind === 'index') {
      var container = this.resolveIndexTarget(node.target, frame);
      var idxInfo = this.readIndexValue(node, frame);
      if (idxInfo.index < 0 || idxInfo.index >= container.length) {
        throw runtimeError(
          'array index ' + idxInfo.index + ' is out of bounds for ' + container.label + ' (size ' + container.length + ')',
          node.line
        );
      }
      return {
        variable: container.variable || null,
        typeName: container.elementType,
        get: function () {
          var element = container.get(idxInfo.index);
          if (element === UNINIT) {
            throw runtimeError("reading uninitialized element '" + container.label + '[' + idxInfo.index + "]'", node.line);
          }
          return element;
        },
        set: function (value) {
          container.set(idxInfo.index, value);
          return container.get(idxInfo.index);
        }
      };
    }
    throw runtimeError('expression is not assignable', node.line);
  };

  Interpreter.prototype.applyBinary = function (op, left, right, line) {
    if (left === UNINIT || right === UNINIT) {
      throw runtimeError('reading an uninitialized value', line);
    }
    switch (op) {
      case '+':
      case '-':
      case '*': {
        var a = asNumber(left, line, "operator '" + op + "'");
        var b = asNumber(right, line, "operator '" + op + "'");
        var floatResult = isFloatValue(left) || isFloatValue(right);
        var result = op === '+' ? a + b : op === '-' ? a - b : a * b;
        return floatResult ? makeFloat(result) : result;
      }
      case '/': {
        if (isFloatValue(left) || isFloatValue(right)) {
          var fa = asNumber(left, line, "operator '/'");
          var fb = asNumber(right, line, "operator '/'");
          if (fb === 0) {
            throw runtimeError('division by zero', line);
          }
          return makeFloat(fa / fb);
        }
        var ia = asNumber(left, line, "operator '/'");
        var ib = asNumber(right, line, "operator '/'");
        if (ib === 0) {
          throw runtimeError('division by zero', line);
        }
        return Math.trunc(ia / ib);
      }
      case '%': {
        if (isFloatValue(left) || isFloatValue(right)) {
          throw runtimeError("operator '%' requires integer operands", line);
        }
        var ma = asNumber(left, line, "operator '%'");
        var mb = asNumber(right, line, "operator '%'");
        if (mb === 0) {
          throw runtimeError('division by zero in %', line);
        }
        return Math.trunc(ma) % Math.trunc(mb);
      }
      case '<<':
      case '>>':
      case '&':
      case '|':
      case '^': {
        if (isFloatValue(left) || isFloatValue(right)) {
          throw runtimeError("operator '" + op + "' requires integer operands", line);
        }
        var ba = Math.trunc(asNumber(left, line, "operator '" + op + "'"));
        var bb = Math.trunc(asNumber(right, line, "operator '" + op + "'"));
        if (op === '<<') {
          return ba << bb;
        }
        if (op === '>>') {
          return ba >> bb;
        }
        if (op === '&') {
          return ba & bb;
        }
        if (op === '|') {
          return ba | bb;
        }
        return ba ^ bb;
      }
      case '<':
      case '<=':
      case '>':
      case '>=':
      case '==':
      case '!=': {
        if (typeof left === 'string' || typeof right === 'string' || Array.isArray(left) || Array.isArray(right)) {
          throw runtimeError('comparing strings or arrays is not supported by the visualizer', line);
        }
        var ca = asNumber(left, line, "comparison '" + op + "'");
        var cb = asNumber(right, line, "comparison '" + op + "'");
        var a2 = typeof left === 'boolean' ? (left ? 1 : 0) : ca;
        var b2 = typeof right === 'boolean' ? (right ? 1 : 0) : cb;
        if (op === '<') return a2 < b2;
        if (op === '<=') return a2 <= b2;
        if (op === '>') return a2 > b2;
        if (op === '>=') return a2 >= b2;
        if (op === '==') return a2 === b2;
        return a2 !== b2;
      }
    }
    throw runtimeError("operator '" + op + "' is not supported by the visualizer", line);
  };

  Interpreter.prototype.evalBinary = function (node, frame) {
    if (node.op === '&&') {
      if (!truthyValue(this.evalExpr(node.left, frame))) {
        return false;
      }
      return truthyValue(this.evalExpr(node.right, frame));
    }
    if (node.op === '||') {
      if (truthyValue(this.evalExpr(node.left, frame))) {
        return true;
      }
      return truthyValue(this.evalExpr(node.right, frame));
    }
    var left = this.evalExpr(node.left, frame);
    var right = this.evalExpr(node.right, frame);
    return this.applyBinary(node.op, left, right, node.line);
  };

  Interpreter.prototype.evalAssign = function (node, frame) {
    var ref = this.resolveRef(node.target, frame);
    frame.line = node.line;
    var value;
    if (node.op === '=') {
      value = this.evalExpr(node.value, frame);
    } else {
      var left = ref.get();
      var right = this.evalExpr(node.value, frame);
      value = this.applyBinary(node.op.slice(0, -1), left, right, node.line);
    }
    return ref.set(value);
  };

  Interpreter.prototype.evalExpr = function (node, frame) {
    frame.line = node.line || frame.line;
    switch (node.kind) {
      case 'num':
        return node.isFloat ? makeFloat(node.value) : node.value;
      case 'str':
        return node.value;
      case 'char':
        return node.value;
      case 'bool':
        return node.value;
      case 'paren':
        return this.evalExpr(node.expr, frame);
      case 'comma':
        this.evalExpr(node.left, frame);
        return this.evalExpr(node.right, frame);
      case 'ident':
        return this.resolveRef(node, frame).get();
      case 'index':
        return this.resolveRef(node, frame).get();
      case 'cast': {
        var value = this.evalExpr(node.expr, frame);
        if (node.targetType.base === 'void') {
          return 0;
        }
        return coerceForType(node.targetType.base, value, node.line);
      }
      case 'sizeofType':
        return this.sizeOfType(node.targetType);
      case 'sizeofExpr': {
        var ref = this.resolveRef(node.expr, frame);
        if (!ref.variable) {
          throw unsupportedError('sizeof on this expression is not supported by the visualizer', node.line);
        }
        return this.sizeOfVariable(ref.variable);
      }
      case 'unary': {
        var operand = this.evalExpr(node.expr, frame);
        if (node.op === '!') {
          return !truthyValue(operand);
        }
        if (node.op === '+') {
          asNumber(operand, node.line, "unary '+'");
          return operand;
        }
        var numeric = asNumber(operand, node.line, "unary '" + node.op + "'");
        if (node.op === '-') {
          return isFloatValue(operand) ? makeFloat(-numeric) : -numeric;
        }
        if (node.op === '~') {
          if (isFloatValue(operand)) {
            throw runtimeError("operator '~' requires an integer operand", node.line);
          }
          return ~Math.trunc(numeric);
        }
        throw runtimeError("unknown unary operator '" + node.op + "'", node.line);
      }
      case 'update': {
        var updateRef = this.resolveRef(node.target, frame);
        var oldValue = updateRef.get();
        var delta = node.op === '++' ? 1 : -1;
        var oldNumber = asNumber(oldValue, node.line, "operator '" + node.op + "'");
        var newValue = isFloatValue(oldValue) ? makeFloat(oldNumber + delta) : oldNumber + delta;
        updateRef.set(newValue);
        return node.prefix ? newValue : oldValue;
      }
      case 'binary':
        return this.evalBinary(node, frame);
      case 'assign':
        return this.evalAssign(node, frame);
      case 'ternary':
        return truthyValue(this.evalExpr(node.cond, frame))
          ? this.evalExpr(node.then, frame)
          : this.evalExpr(node.else, frame);
      case 'call':
        return this.evalCall(node, frame);
      default:
        throw runtimeError("unsupported expression '" + node.kind + "'", node.line || 0);
    }
  };

  var UNSUPPORTED_FUNCTIONS = {
    scanf: 'reading input with scanf is not supported by the visualizer',
    fscanf: 'reading input with fscanf is not supported by the visualizer',
    sscanf: 'sscanf is not supported by the visualizer',
    gets: 'reading input with gets is not supported by the visualizer',
    fgets: 'reading input with fgets is not supported by the visualizer',
    getchar: 'reading input with getchar is not supported by the visualizer',
    fgetc: 'reading input with fgetc is not supported by the visualizer',
    malloc: 'dynamic allocation with malloc is not supported by the visualizer',
    calloc: 'dynamic allocation with calloc is not supported by the visualizer',
    realloc: 'dynamic allocation with realloc is not supported by the visualizer',
    free: 'dynamic allocation with free is not supported by the visualizer',
    exit: 'exit() is not supported by the visualizer',
    system: 'system() is not supported by the visualizer',
    rand: 'rand() is not supported by the visualizer',
    srand: 'srand() is not supported by the visualizer',
    time: 'time() is not supported by the visualizer',
    sprintf: 'sprintf is not supported by the visualizer',
    fopen: 'file I/O is not supported by the visualizer',
    fclose: 'file I/O is not supported by the visualizer',
    fprintf: 'file I/O is not supported by the visualizer'
  };

  Interpreter.prototype.evalCall = function (node, frame) {
    frame.line = node.line;
    var name = node.name;
    var args = [];
    for (var i = 0; i < node.args.length; i++) {
      args.push(this.evalExpr(node.args[i], frame));
    }
    if (name === 'printf') {
      if (args.length === 0) {
        throw runtimeError('printf requires a format string', node.line);
      }
      if (typeof args[0] !== 'string') {
        throw runtimeError('printf format must be a string literal', node.line);
      }
      this.emit(formatPrintf(args[0], args.slice(1), node.line), node.line);
      return 0;
    }
    if (name === 'puts') {
      if (args.length !== 1) {
        throw runtimeError('puts expects one argument', node.line);
      }
      var putsText;
      if (typeof args[0] === 'string') {
        putsText = args[0];
      } else if (isCharArray(args[0])) {
        putsText = charArrayText(args[0]);
        if (putsText === null) {
          throw runtimeError('puts read an uninitialized character array', node.line);
        }
      } else {
        throw runtimeError('puts expects a string or char array', node.line);
      }
      this.emit(putsText + '\n', node.line);
      return 0;
    }
    if (name === 'putchar') {
      if (args.length !== 1) {
        throw runtimeError('putchar expects one argument', node.line);
      }
      var code;
      if (typeof args[0] === 'string' && args[0].length > 0) {
        code = args[0].charCodeAt(0);
      } else if (isFloatValue(args[0])) {
        code = Math.trunc(args[0].value);
      } else {
        code = Math.trunc(asNumber(args[0], node.line, 'putchar'));
      }
      this.emit(String.fromCharCode(code & 0xff), node.line);
      return code;
    }
    if (name === 'print' || name === 'println') {
      if (args.length === 0) {
        throw runtimeError(name + ' requires a format string', node.line);
      }
      var printText = formatCplusPrint(args[0], args.slice(1), node.line);
      this.emit(printText + (name === 'println' ? '\n' : ''), node.line);
      return 0;
    }
    if (name === 'strlen') {
      if (args.length !== 1) {
        throw runtimeError('strlen expects one argument', node.line);
      }
      if (typeof args[0] === 'string') {
        return args[0].length;
      }
      if (isCharArray(args[0])) {
        var text = charArrayText(args[0]);
        if (text === null) {
          throw runtimeError('strlen read an uninitialized character array', node.line);
        }
        return text.length;
      }
      throw runtimeError('strlen expects a string or char array', node.line);
    }
    if (name === 'abs') {
      if (args.length !== 1) {
        throw runtimeError('abs expects one argument', node.line);
      }
      var absValue = asNumber(args[0], node.line, 'abs');
      return isFloatValue(args[0]) ? makeFloat(Math.abs(absValue)) : Math.abs(Math.trunc(absValue));
    }
    if (Object.prototype.hasOwnProperty.call(UNSUPPORTED_FUNCTIONS, name)) {
      throw unsupportedError(UNSUPPORTED_FUNCTIONS[name], node.line);
    }
    var fn = this.functions[name];
    if (!fn) {
      if (this.prototypes[name]) {
        throw runtimeError("function '" + name + "' is declared but never defined", node.line);
      }
      throw runtimeError("unknown function '" + name + "'", node.line);
    }
    return this.invokeFunction(fn, args, node.line, frame);
  };

  Interpreter.prototype.invokeFunction = function (fn, args, callLine, callerFrame) {
    if (args.length !== fn.params.length) {
      throw runtimeError(
        "function '" + fn.name + "' expects " + fn.params.length + " argument(s), got " + args.length,
        callLine
      );
    }
    if (this.stack.length >= this.maxDepth) {
      throw runtimeError('maximum call depth of ' + this.maxDepth + ' exceeded', callLine);
    }
    if (callerFrame) {
      callerFrame.line = callLine;
    }
    var frame = new Frame(fn.name, fn, callLine);
    var scope = frame.scopes[0];
    for (var i = 0; i < fn.params.length; i++) {
      var param = fn.params[i];
      var arg = args[i];
      var variable;
      if (param.array) {
        if (!Array.isArray(arg)) {
          throw runtimeError(
            "parameter '" + param.name + "' of '" + fn.name + "' expects an array",
            callLine
          );
        }
        if (arg.__elementType && arg.__elementType !== param.type.base) {
          throw runtimeError(
            "parameter '" + param.name + "' of '" + fn.name + "' expects an array of " + param.type.base + ', got ' + arg.__elementType,
            callLine
          );
        }
        variable = {
          name: param.name,
          kind: 'array',
          elementType: param.type.base,
          dims: [arg.length],
          value: arg,
          isArg: true
        };
      } else if (param.type.pointer > 0) {
        var strValue = arg;
        if (isCharArray(arg)) {
          var converted = charArrayText(arg);
          if (converted === null) {
            throw runtimeError("uninitialized char array passed to parameter '" + param.name + "'", callLine);
          }
          strValue = converted;
        }
        if (typeof strValue !== 'string') {
          throw runtimeError("parameter '" + param.name + "' of '" + fn.name + "' expects a string", callLine);
        }
        variable = {
          name: param.name,
          kind: 'string',
          typeName: 'char *',
          value: strValue,
          isArg: true
        };
      } else {
        variable = {
          name: param.name,
          kind: 'scalar',
          typeName: param.type.base,
          value: coerceForType(param.type.base, arg, callLine),
          isArg: true
        };
      }
      scope.set(param.name, variable);
      frame.argOrder.push(param.name);
    }
    this.stack.push(frame);
    this.record(
      'call',
      callLine,
      'Call ' + fn.name + '(' + args.map(describeValue).join(', ') + ')'
    );
    var returnValue = undefined;
    var hasReturnValue = false;
    try {
      this.execStatement(fn.body, frame);
    } catch (signal) {
      if (signal instanceof ReturnSignal) {
        hasReturnValue = signal.value !== undefined;
        returnValue = signal.value;
      } else {
        this.stack.pop();
        throw signal;
      }
    }
    this.stack.pop();
    if (fn.returnType.base === 'void') {
      returnValue = undefined;
    } else {
      if (!hasReturnValue) {
        if (fn.name === 'main') {
          returnValue = 0;
        } else {
          throw runtimeError("function '" + fn.name + "' ended without returning a value", callLine);
        }
      } else {
        returnValue = coerceForType(fn.returnType.base, returnValue, callLine);
      }
    }
    this.record(
      'return',
      callLine,
      fn.returnType.base === 'void'
        ? fn.name + '(' + args.map(describeValue).join(', ') + ') returned'
        : fn.name + '(' + args.map(describeValue).join(', ') + ') returned ' + describeValue(returnValue)
    );
    return returnValue === undefined ? 0 : returnValue;
  };

  Interpreter.prototype.runMain = function (mainFunc) {
    var frame = new Frame('main', mainFunc, mainFunc.line);
    this.stack.push(frame);
    var exitCode = 0;
    try {
      this.execStatement(mainFunc.body, frame);
    } catch (signal) {
      if (signal instanceof ReturnSignal) {
        exitCode = signal.value === undefined ? 0 : Math.trunc(asNumber(signal.value, mainFunc.line, 'main return value'));
      } else {
        throw signal;
      }
    }
    this.stack.pop();
    this.record('end', mainFunc.endLine || mainFunc.line, 'Program exited with code ' + exitCode);
    this.exitCode = exitCode;
  };

  // ---------------------------------------------------------------------------
  // Public API
  // ---------------------------------------------------------------------------

  function visualize(source, options) {
    options = options || {};
    var lines = String(source).replace(/\r\n?/g, '\n').split('\n');
    var interp = null;
    try {
      var prepared = preprocess(source);
      var tokens = new Lexer(prepared.text, prepared.macros, Object.create(null)).run();
      var parser = new Parser(tokens, lines);
      var program = parser.parseProgram();
      if (!program.functions.main) {
        throw syntaxError('no main function found; the visualizer needs an int main(void)', 1);
      }
      if (program.functions.main.params.length > 0) {
        throw unsupportedError('main with parameters is not supported by the visualizer (use int main(void))', program.functions.main.line);
      }
      interp = new Interpreter(lines, options, program);
      interp.runMain(program.functions.main);
      return {
        ok: true,
        error: null,
        steps: interp.steps,
        exitCode: interp.exitCode,
        output: interp.output,
        lines: lines
      };
    } catch (error) {
      var vizError;
      if (error instanceof VizError) {
        vizError = error;
      } else {
        vizError = new VizError('internal', error && error.message ? error.message : String(error), 0);
      }
      return {
        ok: false,
        error: { type: vizError.type, message: vizError.message, line: vizError.line },
        steps: interp ? interp.steps : [],
        exitCode: null,
        output: interp ? interp.output : '',
        lines: lines
      };
    }
  }

  var api = {
    visualize: visualize,
    MAX_STEPS: MAX_STEPS_DEFAULT,
    MAX_DEPTH: MAX_DEPTH_DEFAULT,
    supported: [
      'int, long, short, char, float, double, bool, unsigned and fixed-width integer types',
      'local scalar variables and 1D/2D arrays with braced or string initializers',
      'char * strings, char arrays and index access',
      'arithmetic, comparison, logical, bitwise, conditional and assignment expressions',
      'if/else, for, while, do-while, break, continue, return',
      'functions with arguments, array parameters, return values and recursion',
      'printf, puts, putchar, print/println with {} placeholders, strlen, abs',
      'object-like #define macros and ignored #include lines'
    ],
    unsupported: [
      'pointers other than char * strings, address-of, dereference, pointer arithmetic',
      'struct, union, enum, class, typedef, auto, switch/case, goto, labels, try/catch, new/delete',
      'C+ stdlib types (string<>, vector<>, array<>, map<>, set<>, ...) and their methods',
      'global variables and functions returning pointers',
      'scanf/getchar input, file I/O, malloc/calloc/realloc/free, system, rand',
      'main with parameters',
      'string comparison and string arithmetic'
    ]
  };

  if (typeof module === 'object' && module.exports) {
    module.exports = api;
  }
  if (root) {
    root.CPlusVisualizer = api;
  }
})(typeof window !== 'undefined' ? window : (typeof globalThis !== 'undefined' ? globalThis : this));

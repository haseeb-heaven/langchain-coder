/* C+ playground UI: CodeMirror editor, examples, Run/Compile, terminal output. */
(function () {
  'use strict';

  var editor = null;
  var examples = window.CPLUS_EXAMPLES || [];
  var running = false;
  var action = 'run';

  var select = document.getElementById('example-select');
  var newButton = document.getElementById('new-button');
  var saveButton = document.getElementById('save-button');
  var resetButton = document.getElementById('reset-button');
  var runButton = document.getElementById('run-button');
  var runButtonLabel = document.getElementById('run-button-label');
  var runMenuButton = document.getElementById('run-menu-button');
  var runMenu = document.getElementById('run-menu');
  var argsInput = document.getElementById('compiler-args');
  var stdinInput = document.getElementById('stdin-input');
  var output = document.getElementById('output');
  var statusPill = document.getElementById('run-status');
  var previewBanner = document.getElementById('preview-banner');
  var textarea = document.getElementById('code-editor');
  var visualizeButton = document.getElementById('visualize-button');
  var visualizerPanel = document.getElementById('visualizer-panel');
  var visualizerStatus = document.getElementById('visualizer-status');
  var visualizerError = document.getElementById('visualizer-error');
  var vizFirstButton = document.getElementById('viz-first-button');
  var vizPrevButton = document.getElementById('viz-prev-button');
  var vizPlayButton = document.getElementById('viz-play-button');
  var vizNextButton = document.getElementById('viz-next-button');
  var vizLastButton = document.getElementById('viz-last-button');
  var vizSpeed = document.getElementById('viz-speed');
  var vizPosition = document.getElementById('viz-position');
  var vizDescription = document.getElementById('viz-description');
  var vizStack = document.getElementById('viz-stack');
  var vizVariables = document.getElementById('viz-variables');
  var vizOutput = document.getElementById('viz-output');

  var visualizer = {
    result: null,
    index: 0,
    timer: null,
    playing: false,
    highlightedLine: null,
    suspendChange: false
  };

  function defineCPlusMode() {
    if (!window.CodeMirror || typeof window.CodeMirror.defineSimpleMode !== 'function') {
      return;
    }
    if (window.CodeMirror.modes && window.CodeMirror.modes.cplus) {
      return;
    }

    window.CodeMirror.defineSimpleMode('cplus', {
      start: [
        { regex: /\/\*/, token: 'comment', next: 'blockComment' },
        { regex: /\/\/.*/, token: 'comment' },
        { regex: /#\s*[A-Za-z_]\w*/, token: 'meta' },
        { regex: /"(?:[^\\"]|\\.)*"/, token: 'string' },
        { regex: /'(?:[^\\']|\\.)*'/, token: 'string' },
        { regex: /\b(?:0[xX][0-9a-fA-F]+|0[bB][01]+|\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)[uUlLfF]*\b/, token: 'number' },
        { regex: /\b(?:if|else|for|while|do|switch|case|default|break|continue|return|goto|try|catch|throw|class|struct|enum|union|typedef|const|static|extern|inline|volatile|register|auto|signed|unsigned|sizeof|void|public|private|protected|namespace|template|using|new|delete|owned|as|true|false|nullptr|NULL)\b/, token: 'keyword' },
        { regex: /\b(?:int|char|short|long|float|double|bool|size_t|ssize_t|ptrdiff_t|int8_t|int16_t|int32_t|int64_t|uint8_t|uint16_t|uint32_t|uint64_t|uintptr_t|Exception|array|vector|string|map|set|unordered_map|unordered_set|stack|arena|data_stack)\b/, token: 'type' },
        { regex: /\b(?:println|print|printf|fprintf|snprintf|malloc_s|calloc_s|realloc_s|free_s|memcpy_s|strcpy_s|main)\b/, token: 'builtin' },
        { regex: /\b[A-Za-z_]\w*(?=\s*\()/, token: 'def' },
        { regex: /[A-Za-z_]\w*/, token: 'variable' },
        { regex: /[{}()\[\]]/, token: 'bracket' },
        { regex: /[+\-*\/%=<>!&|^~?:;,.]+/, token: 'operator' }
      ],
      blockComment: [
        { regex: /.*?\*\//, token: 'comment', next: 'start' },
        { regex: /.*/, token: 'comment' }
      ],
      meta: {
        dontIndentStates: ['blockComment'],
        lineComment: '//'
      }
    });
  }

  function setStatus(text, state) {
    if (!statusPill) {
      return;
    }
    statusPill.textContent = text;
    statusPill.setAttribute('data-state', state);
  }

  function clearOutput() {
    output.textContent = '';
  }

  function appendLine(text, className) {
    var line = document.createElement('span');
    line.className = 'terminal-line ' + (className || 'output');
    line.textContent = text;
    output.appendChild(line);
  }

  function appendBlock(text, className) {
    String(text || '').split(/\r?\n/).forEach(function (line) {
      appendLine(line, className);
    });
  }

  function printWelcome() {
    clearOutput();
    appendLine('C+ playground', 'prompt');
    appendLine('Edit C+ source, choose Compile or Run, then press the button (Ctrl+Enter or F9).', 'muted');
    if (window.CPLUS_WASM_CONFIG && window.CPLUS_WASM_CONFIG.enabled !== true) {
      appendLine('Compiler mode: preview (WASM compiler not bundled).', 'warn');
    } else {
      appendLine('Compiler mode: WASM.', 'muted');
    }
    output.scrollTop = 0;
  }

  function currentExample() {
    var id = select && select.value;
    for (var i = 0; i < examples.length; i++) {
      if (examples[i].id === id) {
        return examples[i];
      }
    }
    return examples[0] || null;
  }

  function loadExample(id) {
    var example = examples[0];
    for (var i = 0; i < examples.length; i++) {
      if (examples[i].id === id) {
        example = examples[i];
        break;
      }
    }
    if (!example) {
      return;
    }

    if (select) {
      select.value = example.id;
    }
    if (stdinInput) {
      stdinInput.value = typeof example.stdin === 'string' ? example.stdin : '';
    }
    resetVisualizer({ hide: true });
    if (editor) {
      editor.setValue(example.code);
      editor.clearHistory();
    } else if (textarea) {
      textarea.value = example.code;
    }
    printWelcome();
    appendLine('', 'output');
    appendLine('/* Loaded example: ' + example.name + ' */', 'muted');
    setStatus('Ready', 'ready');
  }

  function setRunning(isRunning) {
    running = isRunning;
    if (runButton) {
      runButton.disabled = isRunning;
    }
    if (runMenuButton) {
      runMenuButton.disabled = isRunning;
    }
    if (visualizeButton) {
      visualizeButton.disabled = isRunning;
    }
  }

  function getArgs() {
    return argsInput ? argsInput.value.trim() : '';
  }

  function getStdin() {
    if (!stdinInput) return '';
    var v = stdinInput.value;
    if (v === '') return '';
    return v.replace(/\\n/g, '\n') + (v.endsWith('\\n') ? '' : '\n');
  }

  function commandLine() {
    var args = getArgs();
    var base = 'c+ main.cp -o main';
    if (args) {
      base = 'c+ ' + args + ' main.cp -o main';
    }
    return action === 'compile' ? base : base + ' && ./main';
  }

  function setAction(nextAction) {
    action = nextAction === 'compile' ? 'compile' : 'run';
    if (runButtonLabel) {
      runButtonLabel.textContent = action === 'compile' ? 'Compile' : 'Run';
    }
    if (runButton) {
      runButton.setAttribute('data-action', action);
      runButton.title = (action === 'compile' ? 'Compile' : 'Run') + ' (Ctrl+Enter or F9)';
    }
    if (runMenu) {
      var items = runMenu.querySelectorAll('[data-action]');
      for (var i = 0; i < items.length; i++) {
        var selected = items[i].getAttribute('data-action') === action;
        items[i].setAttribute('aria-checked', selected ? 'true' : 'false');
      }
    }
  }

  function closeRunMenu() {
    if (runMenu) {
      runMenu.hidden = true;
    }
    if (runMenuButton) {
      runMenuButton.setAttribute('aria-expanded', 'false');
    }
  }

  function openRunMenu() {
    if (runMenu) {
      runMenu.hidden = false;
    }
    if (runMenuButton) {
      runMenuButton.setAttribute('aria-expanded', 'true');
    }
  }

  function runCode() {
    if (running) {
      return;
    }

    var source = editor ? editor.getValue() : (textarea ? textarea.value : '');
    var args = getArgs();
    var stdin = getStdin();
    var selectedAction = action;

    resetVisualizer({ hide: true });
    setRunning(true);
    clearOutput();
    appendLine('$ ' + commandLine(), 'prompt');
    appendLine(selectedAction === 'compile' ? 'Compiling in the browser...' : 'Compiling and running in the browser...', 'muted');
    setStatus(selectedAction === 'compile' ? 'Compiling…' : 'Running…', 'running');

    window.CPlusCompiler.run(source, { action: selectedAction, args: args, stdin: stdin }).then(function (result) {
      if (result.preview) {
        appendBlock(result.stderr, 'warn');
        setStatus('Preview mode', 'preview');
        appendLine('', 'output');
        appendLine('No compiler output — preview mode.', 'muted');
        return;
      }

      if (result.stdout) {
        appendBlock(result.stdout, 'output');
      }
      if (result.stderr) {
        appendBlock(result.stderr, 'error');
      }
      appendLine('', 'output');
      if (selectedAction === 'compile') {
        appendLine(result.success ? 'Compilation succeeded.' : 'Compilation failed (exit code ' + result.exitCode + ').', result.success ? 'success' : 'error');
        setStatus(result.success ? 'Compiled' : 'Failed', result.success ? 'done' : 'error');
      } else {
        appendLine('Process exited with code ' + result.exitCode + '.', result.success ? 'success' : 'error');
        setStatus(result.success ? 'Done' : 'Failed', result.success ? 'done' : 'error');
      }
    }).catch(function (error) {
      appendLine('Playground error: ' + (error && error.message ? error.message : String(error)), 'error');
      setStatus('Error', 'error');
    }).then(function () {
      setRunning(false);
    });
  }

  function initEditor() {
    defineCPlusMode();

    if (window.CodeMirror && textarea) {
      editor = window.CodeMirror.fromTextArea(textarea, {
        mode: 'cplus',
        theme: 'material-darker',
        lineNumbers: true,
        indentUnit: 4,
        tabSize: 4,
        indentWithTabs: false,
        matchBrackets: true,
        autoCloseBrackets: true,
        lineWrapping: true,
        extraKeys: {
          'Ctrl-Enter': runCode,
          'Cmd-Enter': runCode,
          'F9': runCode,
          'Tab': function (cm) {
            if (cm.somethingSelected()) {
              cm.indentSelection('add');
            } else {
              cm.replaceSelection('    ', 'end');
            }
          }
        }
      });
      editor.on('change', function () {
        if (visualizer.suspendChange) {
          return;
        }
        if (visualizerPanel && !visualizerPanel.hidden) {
          resetVisualizer({ hide: true });
        }
      });
    }
  }

  function clearChildren(node) {
    if (!node) {
      return;
    }
    while (node.firstChild) {
      node.removeChild(node.firstChild);
    }
  }

  function makeElement(tag, className, text) {
    var node = document.createElement(tag);
    if (className) {
      node.className = className;
    }
    if (text !== undefined && text !== null) {
      node.textContent = text;
    }
    return node;
  }

  function setVizStatus(text, state) {
    if (!visualizerStatus) {
      return;
    }
    visualizerStatus.textContent = text;
    visualizerStatus.setAttribute('data-state', state);
  }

  function hideVizError() {
    if (!visualizerError) {
      return;
    }
    visualizerError.hidden = true;
    visualizerError.textContent = '';
  }

  function showVizError(message) {
    if (!visualizerError) {
      return;
    }
    visualizerError.textContent = message;
    visualizerError.hidden = false;
  }

  function stopVizPlayback() {
    if (visualizer.timer) {
      clearTimeout(visualizer.timer);
      visualizer.timer = null;
    }
    var wasPlaying = visualizer.playing;
    visualizer.playing = false;
    if (wasPlaying) {
      updateVizButtons();
    }
  }

  function clearVizHighlight() {
    if (!editor || visualizer.highlightedLine === null) {
      visualizer.highlightedLine = null;
      return;
    }
    visualizer.suspendChange = true;
    try {
      editor.removeLineClass(visualizer.highlightedLine, 'background', 'cm-viz-line');
      editor.removeLineClass(visualizer.highlightedLine, 'gutter', 'cm-viz-gutter');
    } finally {
      visualizer.suspendChange = false;
    }
    visualizer.highlightedLine = null;
  }

  function setVizHighlight(line) {
    if (!editor) {
      return;
    }
    clearVizHighlight();
    if (!line || line < 1 || line > editor.lineCount()) {
      return;
    }
    var zeroBased = line - 1;
    visualizer.suspendChange = true;
    try {
      editor.addLineClass(zeroBased, 'background', 'cm-viz-line');
      editor.addLineClass(zeroBased, 'gutter', 'cm-viz-gutter');
      if (typeof editor.scrollIntoView === 'function') {
        editor.scrollIntoView({ line: zeroBased, ch: 0 }, 80);
      }
    } finally {
      visualizer.suspendChange = false;
    }
    visualizer.highlightedLine = zeroBased;
  }

  function makeVarRow(variable) {
    var row = makeElement('div', 'viz-var-row');
    row.appendChild(makeElement('span', 'viz-var-name', variable.name));
    row.appendChild(makeElement('span', 'viz-var-type', '(' + variable.type + ')'));
    row.appendChild(makeElement('span', 'viz-var-value', '= ' + variable.value));
    return row;
  }

  function renderVizStack(stack) {
    clearChildren(vizStack);
    if (!vizStack) {
      return;
    }
    if (!stack || stack.length === 0) {
      vizStack.appendChild(makeElement('div', 'viz-empty', 'Stack empty — program finished.'));
      return;
    }
    stack.forEach(function (frame, index) {
      var card = makeElement('div', 'viz-frame' + (index === stack.length - 1 ? ' is-current' : ''));
      var head = makeElement('div', 'viz-frame-head');
      head.appendChild(makeElement('span', 'viz-fn-name', frame.name + '()'));
      head.appendChild(makeElement('span', 'viz-frame-line', 'line ' + frame.line));
      card.appendChild(head);
      var vars = makeElement('div', 'viz-frame-vars');
      if (frame.args && frame.args.length) {
        vars.appendChild(makeElement('div', 'viz-section-label', 'args'));
        frame.args.forEach(function (variable) {
          vars.appendChild(makeVarRow(variable));
        });
      }
      if (frame.locals && frame.locals.length) {
        vars.appendChild(makeElement('div', 'viz-section-label', 'locals'));
        frame.locals.forEach(function (variable) {
          vars.appendChild(makeVarRow(variable));
        });
      }
      if ((!frame.args || !frame.args.length) && (!frame.locals || !frame.locals.length)) {
        vars.appendChild(makeElement('div', 'viz-empty', 'no variables yet'));
      }
      card.appendChild(vars);
      vizStack.appendChild(card);
    });
  }

  function renderVizVariables(stack) {
    clearChildren(vizVariables);
    if (!vizVariables) {
      return;
    }
    if (!stack || stack.length === 0) {
      vizVariables.appendChild(makeElement('div', 'viz-empty', 'No active frame.'));
      return;
    }
    var current = stack[stack.length - 1];
    var variables = (current.args || []).concat(current.locals || []);
    if (variables.length === 0) {
      vizVariables.appendChild(makeElement('div', 'viz-empty', 'No variables in scope yet.'));
      return;
    }
    variables.forEach(function (variable) {
      vizVariables.appendChild(makeVarRow(variable));
    });
  }

  function updateVizButtons() {
    var steps = visualizer.result && visualizer.result.steps ? visualizer.result.steps : [];
    var hasSteps = steps.length > 0;
    var atStart = !hasSteps || visualizer.index <= 0;
    var atEnd = !hasSteps || visualizer.index >= steps.length - 1;
    if (vizFirstButton) {
      vizFirstButton.disabled = atStart;
    }
    if (vizPrevButton) {
      vizPrevButton.disabled = atStart;
    }
    if (vizNextButton) {
      vizNextButton.disabled = atEnd;
    }
    if (vizLastButton) {
      vizLastButton.disabled = atEnd;
    }
    if (vizPlayButton) {
      vizPlayButton.disabled = !hasSteps;
      vizPlayButton.textContent = visualizer.playing ? 'Pause' : (atEnd ? 'Replay' : 'Play');
      vizPlayButton.setAttribute('aria-label', visualizer.playing ? 'Pause steps' : 'Play steps');
    }
  }

  function renderVizStep() {
    var result = visualizer.result;
    var steps = result && result.steps ? result.steps : [];
    if (!steps.length) {
      if (vizPosition) {
        vizPosition.textContent = 'Step 0 / 0';
      }
      if (vizDescription) {
        vizDescription.textContent = '';
      }
      clearChildren(vizStack);
      clearChildren(vizVariables);
      if (vizOutput) {
        vizOutput.textContent = '';
      }
      clearVizHighlight();
      updateVizButtons();
      return;
    }
    if (visualizer.index < 0) {
      visualizer.index = 0;
    }
    if (visualizer.index >= steps.length) {
      visualizer.index = steps.length - 1;
    }
    var step = steps[visualizer.index];
    if (vizPosition) {
      vizPosition.textContent = 'Step ' + (visualizer.index + 1) + ' / ' + steps.length + ' · line ' + step.line;
    }
    if (vizDescription) {
      vizDescription.textContent = step.description || '';
    }
    renderVizStack(step.stack);
    renderVizVariables(step.stack);
    if (vizOutput) {
      vizOutput.textContent = step.output || '';
      vizOutput.scrollTop = vizOutput.scrollHeight;
    }
    setVizHighlight(step.line);
    updateVizButtons();
  }

  function jumpViz(index) {
    stopVizPlayback();
    var steps = visualizer.result && visualizer.result.steps ? visualizer.result.steps : [];
    if (!steps.length) {
      renderVizStep();
      return;
    }
    var target = Math.max(0, Math.min(steps.length - 1, index));
    visualizer.index = target;
    renderVizStep();
  }

  function stepViz(delta) {
    stopVizPlayback();
    jumpViz(visualizer.index + delta);
  }

  function startVizPlayback() {
    var steps = visualizer.result && visualizer.result.steps ? visualizer.result.steps : [];
    if (!steps.length) {
      return;
    }
    if (visualizer.index >= steps.length - 1) {
      visualizer.index = 0;
      renderVizStep();
    }
    visualizer.playing = true;
    updateVizButtons();
    var tick = function () {
      visualizer.timer = null;
      if (!visualizer.playing) {
        return;
      }
      var current = visualizer.result && visualizer.result.steps ? visualizer.result.steps : [];
      if (!current.length || visualizer.index >= current.length - 1) {
        stopVizPlayback();
        return;
      }
      visualizer.index++;
      renderVizStep();
      if (visualizer.index >= current.length - 1) {
        stopVizPlayback();
        return;
      }
      var delay = parseInt(vizSpeed ? vizSpeed.value : '650', 10) || 650;
      visualizer.timer = setTimeout(tick, delay);
    };
    var initialDelay = parseInt(vizSpeed ? vizSpeed.value : '650', 10) || 650;
    visualizer.timer = setTimeout(tick, initialDelay);
  }

  function toggleVizPlay() {
    if (visualizer.playing) {
      stopVizPlayback();
    } else {
      startVizPlayback();
    }
  }

  function resetVisualizer(options) {
    stopVizPlayback();
    clearVizHighlight();
    visualizer.result = null;
    visualizer.index = 0;
    if (visualizerPanel) {
      visualizerPanel.hidden = true;
    }
    if (visualizeButton) {
      visualizeButton.setAttribute('aria-expanded', 'false');
    }
    hideVizError();
    if (vizDescription) {
      vizDescription.textContent = '';
    }
    clearChildren(vizStack);
    clearChildren(vizVariables);
    if (vizOutput) {
      vizOutput.textContent = '';
    }
    if (vizPosition) {
      vizPosition.textContent = 'Step 0 / 0';
    }
    setVizStatus('Ready', 'ready');
    updateVizButtons();
    void options;
  }

  function showVisualizerPanel() {
    if (visualizerPanel) {
      visualizerPanel.hidden = false;
    }
    if (visualizeButton) {
      visualizeButton.setAttribute('aria-expanded', 'true');
    }
    if (visualizerPanel && typeof visualizerPanel.scrollIntoView === 'function') {
      try {
        visualizerPanel.scrollIntoView({ block: 'nearest' });
      } catch (error) {}
    }
  }

  function runVisualize() {
    if (running) {
      return;
    }
    stopVizPlayback();
    clearVizHighlight();
    hideVizError();
    var source = editor ? editor.getValue() : (textarea ? textarea.value : '');
    showVisualizerPanel();
    if (!window.CPlusVisualizer || typeof window.CPlusVisualizer.visualize !== 'function') {
      visualizer.result = null;
      visualizer.index = 0;
      setVizStatus('Error', 'error');
      showVizError('The visualizer module did not load. Reload the page and try again.');
      renderVizStep();
      return;
    }
    setVizStatus('Tracing…', 'running');
    var result;
    try {
      result = window.CPlusVisualizer.visualize(source);
    } catch (error) {
      result = {
        ok: false,
        error: { type: 'internal', message: error && error.message ? error.message : String(error), line: 0 },
        steps: [],
        output: '',
        exitCode: null
      };
    }
    visualizer.result = result;
    visualizer.index = 0;
    if (result.ok) {
      renderVizStep();
      setVizStatus('Done', 'done');
      return;
    }
    var err = result.error || { type: 'internal', message: 'Unknown visualizer error', line: 0 };
    var where = err.line ? 'line ' + err.line : '';
    var message;
    if (err.type === 'unsupported') {
      message = "This program is outside the visualizer's supported C+ subset" +
        (where ? ' (' + where + ')' : '') + ': ' + err.message +
        '. Use Run to compile it with the real C+ compiler, or pick a visualizer example such as "Visualizer: Factorial (recursion)".';
      setVizStatus('Unsupported', 'error');
    } else if (err.type === 'syntax') {
      message = 'Cannot visualize this program: syntax error' + (where ? ' at ' + where : '') + ': ' + err.message + '.';
      setVizStatus('Syntax error', 'error');
    } else if (err.type === 'runtime') {
      message = 'Runtime error' + (where ? ' at ' + where : '') + ': ' + err.message +
        '. Steps recorded before the error are accurate.';
      setVizStatus('Runtime error', 'error');
    } else if (err.type === 'limit') {
      message = 'Stopped: ' + err.message + (where ? ' (' + where + ')' : '') +
        '. Showing the steps recorded so far.';
      setVizStatus('Stopped', 'preview');
    } else {
      message = 'Visualizer error: ' + err.message;
      setVizStatus('Error', 'error');
    }
    showVizError(message);
    if (result.steps && result.steps.length) {
      visualizer.index = result.steps.length - 1;
    }
    renderVizStep();
  }

  function initVisualizer() {
    if (visualizeButton) {
      visualizeButton.addEventListener('click', runVisualize);
    }
    if (vizFirstButton) {
      vizFirstButton.addEventListener('click', function () {
        jumpViz(0);
      });
    }
    if (vizPrevButton) {
      vizPrevButton.addEventListener('click', function () {
        stepViz(-1);
      });
    }
    if (vizNextButton) {
      vizNextButton.addEventListener('click', function () {
        stepViz(1);
      });
    }
    if (vizLastButton) {
      vizLastButton.addEventListener('click', function () {
        var steps = visualizer.result && visualizer.result.steps ? visualizer.result.steps : [];
        jumpViz(steps.length - 1);
      });
    }
    if (vizPlayButton) {
      vizPlayButton.addEventListener('click', toggleVizPlay);
    }
    if (vizSpeed) {
      vizSpeed.addEventListener('change', function () {
        if (visualizer.playing) {
          stopVizPlayback();
          startVizPlayback();
        }
      });
    }
    document.addEventListener('keydown', function (event) {
      if (!visualizerPanel || visualizerPanel.hidden) {
        return;
      }
      if (event.target && event.target.closest && event.target.closest('.CodeMirror, input, select, textarea')) {
        return;
      }
      if (event.key === 'ArrowRight') {
        event.preventDefault();
        stepViz(1);
      } else if (event.key === 'ArrowLeft') {
        event.preventDefault();
        stepViz(-1);
      }
    });
    updateVizButtons();
  }

  function initExamples() {
    if (!select) {
      return;
    }
    examples.forEach(function (example) {
      var option = document.createElement('option');
      option.value = example.id;
      option.textContent = example.name;
      select.appendChild(option);
    });

    var initial = examples.length ? examples[0].id : '';
    var requested = '';
    try {
      requested = new URLSearchParams(window.location.search).get('example') || '';
    } catch (error) {
      requested = '';
    }
    var matchesRequest = examples.some(function (example) {
      return example.id === requested;
    });
    if (matchesRequest) {
      initial = requested;
    }
    if (initial) {
      loadExample(initial);
    }
  }

  function init() {
    if (previewBanner && window.CPLUS_WASM_CONFIG && window.CPLUS_WASM_CONFIG.enabled === true) {
      previewBanner.hidden = true;
    }

    initEditor();
    initExamples();
    initVisualizer();
    setAction('run');
    closeRunMenu();

    if (select) {
      select.addEventListener('change', function () {
        loadExample(select.value);
        if (editor) {
          editor.focus();
        }
      });
    }

    if (resetButton) {
      resetButton.addEventListener('click', function () {
        loadExample(select ? select.value : '');
      });
    }

    if (newButton) {
      newButton.addEventListener('click', function () {
        if (editor) {
          editor.setValue('');
          editor.clearHistory();
          editor.focus();
        } else if (textarea) {
          textarea.value = '';
          textarea.focus();
        }
        resetVisualizer({ hide: true });
        clearOutput();
        appendLine('C+ playground', 'prompt');
        appendLine('New file created.', 'muted');
        setStatus('Ready', 'ready');
      });
    }

    if (saveButton) {
      saveButton.addEventListener('click', function () {
        var source = editor ? editor.getValue() : (textarea ? textarea.value : '');
        var blob = new Blob([source], { type: 'text/plain;charset=utf-8' });
        var url = URL.createObjectURL(blob);
        var a = document.createElement('a');
        a.href = url;
        a.download = 'main.cp';
        document.body.appendChild(a);
        a.click();
        document.body.removeChild(a);
        URL.revokeObjectURL(url);
        setStatus('Saved', 'ready');
      });
    }

    if (runButton) {
      runButton.addEventListener('click', runCode);
    }

    if (runMenuButton) {
      runMenuButton.addEventListener('click', function (event) {
        event.preventDefault();
        event.stopPropagation();
        if (runMenu && runMenu.hidden) {
          openRunMenu();
        } else {
          closeRunMenu();
        }
      });
    }

    if (runMenu) {
      runMenu.addEventListener('click', function (event) {
        var item = event.target && event.target.closest ? event.target.closest('[data-action]') : null;
        if (!item) {
          return;
        }
        setAction(item.getAttribute('data-action'));
        closeRunMenu();
        runCode();
      });
    }

    document.addEventListener('click', function (event) {
      if (!runMenu || runMenu.hidden) {
        return;
      }
      var split = document.getElementById('run-split');
      if (split && split.contains(event.target)) {
        return;
      }
      closeRunMenu();
    });

    document.addEventListener('keydown', function (event) {
      if (event.key === 'Escape') {
        closeRunMenu();
        return;
      }
      var isRunKey = event.key === 'F9' ||
        (event.key === 'Enter' && (event.ctrlKey || event.metaKey));
      if (!isRunKey) {
        return;
      }

      // CodeMirror handles keys inside the editor via extraKeys.
      var inEditor = event.target && event.target.closest && event.target.closest('.CodeMirror');
      if (inEditor) {
        return;
      }
      event.preventDefault();
      runCode();
    });

    window.CPlusCompiler.getMode().then(function (mode) {
      if (mode === 'preview') {
        setStatus('Preview mode', 'preview');
      } else {
        setStatus('Ready', 'ready');
      }
    });
  }

  init();
})();

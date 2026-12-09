import { element, button, observe } from './common.js';
import { STEPS } from '../tutorial/steps.js';
import { renderMarkdown, ideLink } from '../documentation/markdown.js';

export function tutorialWindow(ide) {
  const root = element('div', 'tutorial-window');
  const strip = element('div', 'tool-strip tutorial-strip');
  const counter = element('strong');
  const partLabel = element('span', 'tutorial-part');
  const picker = element('select', 'tutorial-picker');
  picker.setAttribute('aria-label', 'Jump to tutorial step');
  picker.title = 'Jump to any tutorial step';
  const groups = new Map();
  for (const [i, item] of STEPS.entries()) {
    const groupName = item.part || 'Tour';
    let group = groups.get(groupName);
    if (!group) {
      group = document.createElement('optgroup');
      group.label = groupName;
      groups.set(groupName, group);
      picker.append(group);
    }
    const option = document.createElement('option');
    option.value = String(i);
    option.textContent = `${i + 1}. ${item.title}`;
    group.append(option);
  }
  const progress = element('div', 'tutorial-progress');
  const progressFill = element('div', 'tutorial-progress-fill');
  progress.setAttribute('role', 'progressbar');
  progress.setAttribute('aria-valuemin', '1');
  progress.setAttribute('aria-valuemax', String(STEPS.length));
  progress.append(progressFill);

  const title = element('h3', 'tutorial-title');
  const body = element('div', 'documentation-page tutorial-body');
  const actions = element('div', 'tutorial-actions');
  const link = ideLink(ide);
  strip.append(counter, partLabel, picker);
  let index = Math.max(0, Math.min(STEPS.length - 1, ide.fs.data.session.tutorialStep ?? 0)), busy = false, renderedStep = -1;
  const step = () => STEPS[index];
  const doIt = button('Do it', 'Perform this step', () => ide.perform(async () => {
    busy = true; render();
    try { await step().action.run(ide); } finally { busy = false; render(); }
  }), 'primary');
  const done = element('span', 'tutorial-done'); done.setAttribute('role', 'status');
  // Finishing or leaving the tour always returns to the development desktop
  // and forgets the step, so the next visit starts from the beginning.
  const finish = () => { ide.fs.setSession({ tutorialDone: true, tutorialStep: 0 }); index = 0; renderedStep = -1; ide.services.layout('development'); };
  const back = button('← Back', 'Previous step', () => go(index - 1));
  const next = button('Next →', 'Next step', () => index === STEPS.length - 1 ? finish() : go(index + 1));
  const exit = button('Exit', 'Leave the tutorial and show the development layout', finish);
  actions.append(doIt, back, next, exit, done);
  root.append(strip, progress, title, body, actions);
  const go = (target, { arrange = true } = {}) => {
    index = Math.max(0, Math.min(STEPS.length - 1, target)); ide.fs.setSession({ tutorialStep: index });
    if (arrange) ide.services.applyLayout(step().layout());
    render(); ide.services.openWindow('tutorial');
  };
  picker.onchange = () => go(Number(picker.value));
  const render = observe(ide, ['machine', 'state', 'network', 'files', 'buffers', 'build'], () => {
    const current = step();
    if (renderedStep !== index) {
      renderedStep = index;
      counter.textContent = `STEP ${index + 1} OF ${STEPS.length}`;
      partLabel.textContent = current.part || '';
      picker.value = String(index);
      progress.setAttribute('aria-valuenow', String(index + 1));
      progressFill.style.width = `${Math.round(((index + 1) / STEPS.length) * 100)}%`;
      title.textContent = current.title;
      body.replaceChildren();
      renderMarkdown(body, current.text, { link, heading: 'h4' });
      body.scrollTop = 0;
    }
    doIt.textContent = busy ? 'Working…' : current.action.label; doIt.title = doIt.ariaLabel = current.action.label; doIt.disabled = busy;
    const complete = !busy && !!current.done?.(ide);
    done.textContent = complete ? '✓ Done' : ''; back.disabled = index === 0;
    next.textContent = index === STEPS.length - 1 ? 'Finish' : 'Next →'; next.classList.toggle('primary', complete);
  }, { root });
  render();
  return { id: 'tutorial', title: 'TUTORIAL', element: root, onFocus: () => doIt.focus(), start: () => go(index), go, get step() { return index; } };
}

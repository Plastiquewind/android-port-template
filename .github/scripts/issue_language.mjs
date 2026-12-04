// Asks for English on issues that are written in another language, and closes them when they stay so.
//
//   node issue_language.mjs check    an issue was opened or edited (GITHUB_EVENT_PATH): label and comment, or
//                                    take the label off again once the issue reads as English
//   node issue_language.mjs sweep    close labelled issues whose request is older than GRACE_DAYS
//   node issue_language.mjs detect   print the verdict for text on stdin (local testing)
//
// Language detection is franc-min (FRANC_MODULE: path to its index.js, default the package name). Short texts,
// code blocks, logs, links and the issue forms' own headings are left out, and an issue counts as not English
// only when the detector is confident, so a misdetection costs a polite comment, never a closed report.
import { pathToFileURL } from 'node:url';
import { readFileSync } from 'node:fs';

const LABEL = 'needs English';
const MARKER = '<!-- issue-language-check -->';
const GRACE_DAYS = 7;
const MIN_LETTERS = 60;          // below this the detector guesses; such issues are left alone
const MIN_OTHER_SCRIPT = 15;     // letters enough when most of them are not Latin
const ENGLISH_SCORE = 0.8;       // English this close to the best guess still counts as English
const TRUSTED = new Set(['OWNER', 'MEMBER', 'COLLABORATOR']);

const REQUEST = `${MARKER}
This issue does not seem to be written in English. Please edit it into English (a machine translation is fine); otherwise it will be closed in ${GRACE_DAYS} days.`;
const CLOSING = 'Closed because it is not in English. You are welcome to open a new issue in English.';

export function cleanText(title, body) {
  let text = `${title ?? ''}\n${body ?? ''}`;
  text = text.replace(/<!--[\s\S]*?-->/g, ' ')
    .replace(/(```|~~~)[\s\S]*?(\1|$)/g, ' ')              // fenced code and logs (also an unclosed fence)
    .replace(/`[^`\n]*`/g, ' ')
    .replace(/!?\[([^\]]*)\]\([^)]*\)/g, '$1')
    .replace(/https?:\/\/\S+/g, ' ');
  const lines = [];
  for (const raw of text.split('\n')) {
    const line = raw.trim();
    if (!line || /^#{1,6}\s/.test(line) || line === '_No response_') continue;   // issue form headings
    const letters = (line.match(/\p{L}/gu) ?? []).length;
    if (letters < line.length * 0.5) continue;                                  // log lines, paths, numbers
    lines.push(line);
  }
  return lines.join('\n');
}

export function verdict(francAll, title, body) {
  const text = cleanText(title, body);
  const letters = text.match(/\p{L}/gu) ?? [];
  // Mostly another script (Cyrillic, Chinese, Arabic ...) is clear from fewer letters: one Chinese character
  // says as much as a word.
  const latin = letters.filter((c) => /\p{Script=Latin}/u.test(c)).length;
  if (letters.length >= MIN_OTHER_SCRIPT && latin < letters.length * 0.5)
    return { result: 'other', reason: 'non-Latin script', letters: letters.length };
  if (letters.length < MIN_LETTERS) return { result: 'short', letters: letters.length };
  const scores = francAll(text, { minLength: 10 });
  const best = scores[0];
  const english = scores.find(([code]) => code === 'eng')?.[1] ?? 0;
  const top = scores.slice(0, 3).map(([code, score]) => `${code} ${score.toFixed(2)}`).join(', ');
  if (best[0] === 'eng' || english >= ENGLISH_SCORE) return { result: 'english', top };
  return { result: 'other', reason: `detected ${best[0]}`, top };
}

async function loadFranc() {
  const where = process.env.FRANC_MODULE;
  const module = await import(where ? pathToFileURL(where).href : 'franc-min');
  return module.francAll;
}

async function api(method, path, body) {
  const response = await fetch(`https://api.github.com/repos/${process.env.GITHUB_REPOSITORY}${path}`, {
    method,
    headers: {
      authorization: `Bearer ${process.env.GITHUB_TOKEN}`,
      accept: 'application/vnd.github+json',
      'x-github-api-version': '2022-11-28',
    },
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  if (!response.ok && response.status !== 404) throw new Error(`${method} ${path}: ${response.status} ${await response.text()}`);
  return response.status === 204 || response.status === 404 ? null : response.json();
}

const hasLabel = (issue) => issue.labels.some((label) => (label.name ?? label) === LABEL);

async function check() {
  const { issue } = JSON.parse(readFileSync(process.env.GITHUB_EVENT_PATH, 'utf8'));
  if (issue.pull_request || issue.state !== 'open' || TRUSTED.has(issue.author_association)) return;
  const found = verdict(await loadFranc(), issue.title, issue.body);
  console.log(`#${issue.number}: ${JSON.stringify(found)}`);
  if (found.result === 'other' && !hasLabel(issue)) {
    await api('POST', `/issues/${issue.number}/labels`, { labels: [LABEL] });
    await api('POST', `/issues/${issue.number}/comments`, { body: REQUEST });
  } else if (found.result === 'english' && hasLabel(issue)) {
    await api('DELETE', `/issues/${issue.number}/labels/${encodeURIComponent(LABEL)}`);
  }
}

async function sweep() {
  const issues = await api('GET', `/issues?state=open&labels=${encodeURIComponent(LABEL)}&per_page=100`) ?? [];
  const deadline = Date.now() - GRACE_DAYS * 24 * 3600 * 1000;
  for (const issue of issues) {
    if (issue.pull_request) continue;
    const comments = await api('GET', `/issues/${issue.number}/comments?per_page=100`) ?? [];
    const asked = comments.find((comment) => comment.body?.includes(MARKER));
    if (!asked || Date.parse(asked.created_at) > deadline) continue;
    await api('POST', `/issues/${issue.number}/comments`, { body: CLOSING });
    await api('PATCH', `/issues/${issue.number}`, { state: 'closed', state_reason: 'not_planned' });
    console.log(`#${issue.number}: closed`);
  }
}

async function detect() {
  const text = readFileSync(0, 'utf8');
  console.log(JSON.stringify(verdict(await loadFranc(), '', text)));
}

const command = process.argv[2];
if (command === 'check') await check();
else if (command === 'sweep') await sweep();
else if (command === 'detect') await detect();
else if (command !== undefined) { console.error(`unknown command ${command}`); process.exit(2); }

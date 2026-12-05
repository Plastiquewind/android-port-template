// Points new issues at earlier ones that report the same problem or ask for the same thing.
//
//   node issue_duplicates.mjs check         an issue was opened (GITHUB_EVENT_PATH): comment and label when a
//                                           likely duplicate is found
//   node issue_duplicates.mjs dry <number>  print what check would say for an existing issue, without writing
//
// The comparison is done by a model from GitHub Models (MODEL), called with the workflow's own token
// (permission models: read), so no secret is needed. Nothing is ever closed: a wrong guess costs one comment,
// and the maintainer closes real duplicates by hand. Owners and collaborators are never checked.
import { readFileSync } from 'node:fs';

const LABEL = 'possible duplicate';
const MARKER = '<!-- issue-duplicate-check -->';
const MODEL = process.env.MODEL ?? 'openai/gpt-4.1-mini';
const CLOSED_DAYS = 90;          // closed issues this recent are candidates too (fixed bugs come back as reports)
const MAX_CANDIDATES = 60;       // the free tier takes about 8000 tokens of input
const EXCERPT = 300;             // characters of each candidate's body
const MAX_MATCHES = 3;
const TRUSTED = new Set(['OWNER', 'MEMBER', 'COLLABORATOR']);

// The issue forms' headings, empty answers, code blocks (diagnostic reports), comments and links say nothing
// about the problem and only use up the model's input.
export function excerpt(body, limit) {
  const text = (body ?? '')
    .replace(/<!--[\s\S]*?-->/g, ' ')
    .replace(/(```|~~~)[\s\S]*?(\1|$)/g, ' ')
    .replace(/!?\[([^\]]*)\]\([^)]*\)/g, '$1')
    .replace(/https?:\/\/\S+/g, ' ')
    .split('\n')
    .map((line) => line.trim())
    .filter((line) => line && line !== '_No response_' && !/^#{1,6}\s/.test(line))
    .join(' ')
    .replace(/\s+/g, ' ');
  return text.length > limit ? `${text.slice(0, limit)}…` : text;
}

async function request(method, url, body) {
  const response = await fetch(url, {
    method,
    headers: {
      authorization: `Bearer ${process.env.GITHUB_TOKEN}`,
      accept: 'application/vnd.github+json',
      'content-type': 'application/json',
      'x-github-api-version': '2022-11-28',
    },
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  const text = await response.text();
  if (!response.ok) throw new Error(`${method} ${url}: ${response.status} ${text.slice(0, 300)}`);
  if (response.status === 204) return null;
  try {
    return JSON.parse(text);
  } catch {
    throw new Error(`${method} ${url}: ${response.status} body is not JSON: ${text.slice(0, 300)}`);
  }
}

const api = (method, path, body) =>
  request(method, `https://api.github.com/repos/${process.env.GITHUB_REPOSITORY}${path}`, body);

async function candidates(issue) {
  const since = new Date(Date.now() - CLOSED_DAYS * 24 * 3600 * 1000).toISOString();
  const open = await api('GET', '/issues?state=open&sort=updated&per_page=100');
  const closed = await api('GET', `/issues?state=closed&sort=updated&since=${since}&per_page=100`);
  return [...open, ...closed]
    .filter((other) => !other.pull_request && other.number !== issue.number
      && Date.parse(other.created_at) < Date.parse(issue.created_at)
      // closed as not English or as a duplicate itself: not where a reporter should be sent
      && !other.labels.some((label) => ['needs English', LABEL, 'duplicate'].includes(label.name))
      && other.state_reason !== 'duplicate')
    .sort((a, b) => b.number - a.number)
    .slice(0, MAX_CANDIDATES);
}

const SYSTEM = `You triage the issue tracker of an Android game port. Given a NEW issue and a list of EARLIER issues, \
find the earlier issues that report the same underlying problem or ask for the same feature, even when the wording, \
device or detail differs (for example "sound lags" and "crackling audio that cuts out" are the same audio bug). \
Issues that only share a topic are not duplicates: a crash and a graphics glitch on the same GPU are different, \
and so are two different control requests. When unsure, leave it out. \
Answer with JSON only: {"duplicates": [{"number": <earlier issue number>, "reason": "<one short sentence>"}]}, \
best match first, an empty list when there is none.`;

async function findDuplicates(issue, earlier) {
  const list = earlier.map((other) =>
    `#${other.number} (${other.state}) ${other.title}\n${excerpt(other.body, EXCERPT)}`).join('\n\n');
  const user = `NEW issue #${issue.number}: ${issue.title}\n${excerpt(issue.body, 1500)}\n\nEARLIER issues:\n\n${list}`;
  const answer = await request('POST', 'https://models.github.ai/inference/chat/completions', {
    model: MODEL,
    temperature: 0,
    response_format: { type: 'json_object' },
    messages: [{ role: 'system', content: SYSTEM }, { role: 'user', content: user }],
  });
  const parsed = JSON.parse(answer.choices[0].message.content);
  const known = new Map(earlier.map((other) => [other.number, other]));
  const seen = new Set();
  return (parsed.duplicates ?? [])
    .filter((match) => known.has(match.number) && !seen.has(match.number) && seen.add(match.number))
    .slice(0, MAX_MATCHES)
    .map((match) => ({ ...match, issue: known.get(match.number) }));
}

function comment(matches) {
  const lines = matches.map(({ issue, reason }) =>
    `- #${issue.number}${issue.state === 'closed' ? ' (closed)' : ''}: ${String(reason ?? '').trim()}`);
  return `${MARKER}
This looks like it may already be reported:

${lines.join('\n')}

If it is the same, please add your device and details there and close this one. If it is different, please say how, and it stays open. (This check is automatic and can be wrong.)`;
}

async function check() {
  const { issue } = JSON.parse(readFileSync(process.env.GITHUB_EVENT_PATH, 'utf8'));
  if (issue.pull_request || issue.state !== 'open' || TRUSTED.has(issue.author_association)) return;
  const matches = await findDuplicates(issue, await candidates(issue));
  console.log(`#${issue.number}: ${JSON.stringify(matches.map(({ number, reason }) => ({ number, reason })))}`);
  if (!matches.length) return;
  await api('POST', `/issues/${issue.number}/labels`, { labels: [LABEL] });
  await api('POST', `/issues/${issue.number}/comments`, { body: comment(matches) });
}

async function dry(number) {
  const issue = await api('GET', `/issues/${number}`);
  const matches = await findDuplicates(issue, await candidates(issue));
  console.log(matches.length ? comment(matches) : `#${number}: no duplicate found`);
}

const command = process.argv[2];
try {
  if (command === 'check') await check();
  else if (command === 'dry') await dry(Number(process.argv[3]));
  else { console.error(`unknown command ${command}`); process.exit(2); }
} catch (error) {
  // A failed model call (rate limit, outage) must not leave a red mark on every new issue.
  console.log(`::warning::duplicate check skipped: ${error.message}`);
}

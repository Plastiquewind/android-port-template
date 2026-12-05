// Asks for one problem per issue when an issue bundles several separate problems or requests, and closes it when it stays so.
//
//   node issue_scope.mjs check         an issue was opened or edited (GITHUB_EVENT_PATH): label and comment, or
//                                      take the label off again once the issue covers a single problem
//   node issue_scope.mjs sweep         close labelled issues whose request is older than GRACE_DAYS
//   node issue_scope.mjs dry <number>  print what check would say for an existing issue, without writing
//
// Uses the same GitHub Models call and workflow token as issue_duplicates.mjs.
import { readFileSync } from 'node:fs';

const LABEL = 'multiple problems';
const MARKER = '<!-- issue-scope-check -->';
const MODEL = process.env.MODEL ?? 'openai/gpt-4.1-mini';
const GRACE_DAYS = 7;
const TRUSTED = new Set(['OWNER', 'MEMBER', 'COLLABORATOR']);
const CLOSING = 'Closed because it covers several separate problems or requests. Please open one issue per problem; you are welcome to do so.';

function excerpt(body, limit) {
  const text = (body ?? '')
    .replace(/<!--[\s\S]*?-->/g, ' ')
    .replace(/(```|~~~)[\s\S]*?(\1|$)/g, ' ')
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
  if (method === 'DELETE' && response.status === 404) return null;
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

const SYSTEM = `You triage the issue tracker of an Android game port. Decide whether the NEW issue reports or asks for \
more than one SEPARATE problem or request, for example a sound bug together with a control request, or two unrelated \
crashes. One problem with several symptoms, or one request with details, is a single problem. Answer with JSON only: \
{"separate": <number of separate problems or requests>, "parts": ["<short description of each>"]}. When unsure, say 1.`;

async function assess(issue) {
  const user = `NEW issue #${issue.number}: ${issue.title}\n${excerpt(issue.body, 2000)}`;
  const answer = await request('POST', 'https://models.github.ai/inference/chat/completions', {
    model: MODEL,
    temperature: 0,
    response_format: { type: 'json_object' },
    messages: [{ role: 'system', content: SYSTEM }, { role: 'user', content: user }],
  });
  const parsed = JSON.parse(answer.choices[0].message.content);
  const parts = Array.isArray(parsed.parts) ? parsed.parts.map((part) => String(part).trim()).filter(Boolean) : [];
  return { separate: Number(parsed.separate) || 1, parts };
}

function comment(parts) {
  const lines = parts.map((part) => `- ${part}`).join('\n');
  return `${MARKER}
This issue seems to cover several separate problems or requests:

${lines}

Please split it: keep one problem per issue, open a separate issue for each one, and edit this issue down to a single problem. Otherwise it will be closed in ${GRACE_DAYS} days. (This check is automatic and can be wrong.)`;
}

const hasLabel = (issue) => issue.labels.some((label) => (label.name ?? label) === LABEL);

async function check() {
  const { issue } = JSON.parse(readFileSync(process.env.GITHUB_EVENT_PATH, 'utf8'));
  if (issue.pull_request || issue.state !== 'open' || TRUSTED.has(issue.author_association)) return;
  const { separate, parts } = await assess(issue);
  const multiple = separate >= 2 && parts.length >= 2;
  console.log(`#${issue.number}: separate=${separate} ${JSON.stringify(parts)}`);
  if (multiple && !hasLabel(issue)) {
    await api('POST', `/issues/${issue.number}/labels`, { labels: [LABEL] });
    await api('POST', `/issues/${issue.number}/comments`, { body: comment(parts) });
  } else if (!multiple && hasLabel(issue)) {
    await api('DELETE', `/issues/${issue.number}/labels/${encodeURIComponent(LABEL)}`);
  }
}

async function sweep() {
  const issues = await api('GET', `/issues?state=open&labels=${encodeURIComponent(LABEL)}&per_page=100`);
  const deadline = Date.now() - GRACE_DAYS * 24 * 3600 * 1000;
  for (const issue of issues) {
    if (issue.pull_request) continue;
    const comments = await api('GET', `/issues/${issue.number}/comments?per_page=100`);
    const asked = comments.filter((comment) => comment.body?.includes(MARKER)).at(-1);
    if (!asked || Date.parse(asked.created_at) > deadline) continue;
    await api('POST', `/issues/${issue.number}/comments`, { body: CLOSING });
    await api('PATCH', `/issues/${issue.number}`, { state: 'closed', state_reason: 'not_planned' });
    console.log(`#${issue.number}: closed`);
  }
}

async function dry(number) {
  const issue = await api('GET', `/issues/${number}`);
  const { separate, parts } = await assess(issue);
  console.log(separate >= 2 && parts.length >= 2 ? comment(parts) : `#${number}: single problem`);
}

const command = process.argv[2];
try {
  if (command === 'check') await check();
  else if (command === 'sweep') await sweep();
  else if (command === 'dry') await dry(Number(process.argv[3]));
  else { console.error(`unknown command ${command}`); process.exit(2); }
} catch (error) {
  // A failed model call (rate limit, outage) must not leave a red mark on every new issue.
  console.log(`::warning::scope check skipped: ${error.message}`);
}

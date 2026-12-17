#!/usr/bin/env node
// Unreal AI Bridge: a stdio <-> HTTP bridge for MCP clients that only start local servers,
// such as the Claude desktop app.
//
//   node unreal-mcp-bridge.mjs [url]          default url: http://127.0.0.1:8000/mcp
//   UNREAL_MCP_TOKEN=<token>                  only if you set an Auth Token in the plugin settings
//
// It starts, and keeps running, while Unreal Editor is closed. Every message is sent to the editor on
// its own connection; while nothing answers, the bridge replies itself ("Unreal Editor isn't running"),
// so the client never marks the server as failed and the tools work as soon as the editor is open.
// Needs Node.js 18 or later. No packages.

import http from 'node:http';
import https from 'node:https';
import readline from 'node:readline';

const BRIDGE_VERSION = '1.0.0';
const SERVER_URL = new URL(process.argv[2] || 'http://127.0.0.1:8000/mcp');
const TOKEN = process.env.UNREAL_MCP_TOKEN || '';
const PROTOCOL_VERSIONS = ['2025-11-25', '2025-06-18', '2025-03-26', '2024-11-05'];

const OFFLINE_TEXT =
  `Unreal Editor isn't running, or its Unreal AI Bridge server is off (nothing answers at ${SERVER_URL}). ` +
  'Ask the user to open their project in Unreal Editor, then try again.';

const INSTRUCTIONS =
  'These tools control a live Unreal Editor through the Unreal AI Bridge plugin. They work while the ' +
  "user's project is open in the editor; if a call says the editor isn't running, ask the user to open it. " +
  'Tools are grouped in toolsets: call list_toolsets, then describe_toolset for schemas, then call_tool ' +
  'with toolset_name, tool_name and arguments.';

// The plugin's tool-search tools, served while the editor is closed. The editor accepts them in either
// tool mode, so they stay valid when it opens. Once it has answered tools/list, its own list is used.
const META_TOOLS = [
  {
    name: 'list_toolsets',
    description:
      'Lists the Unreal Editor toolsets (actors, levels, assets, Blueprints, materials, properties and functions of any object, Python, console, viewport and Play-In-Editor, Live Coding, project files and settings, project skills) with a description of each. Start here.',
    inputSchema: { type: 'object', properties: {} },
    annotations: { readOnlyHint: true, destructiveHint: false, openWorldHint: false },
  },
  {
    name: 'describe_toolset',
    description:
      'Returns the tools in one or more toolsets with their descriptions and input schemas, so you can call them with call_tool.',
    inputSchema: {
      type: 'object',
      properties: {
        toolset_name: { type: 'string', description: 'Toolset to describe, e.g. ActorTools.' },
        toolset_names: { type: 'array', description: 'Several toolsets to describe at once.', items: { type: 'string' } },
      },
    },
    annotations: { readOnlyHint: true, destructiveHint: false, openWorldHint: false },
  },
  {
    name: 'call_tool',
    description:
      "Runs one tool from a toolset in the live Unreal Editor and returns its result. Read the tool's schema with describe_toolset first.",
    inputSchema: {
      type: 'object',
      properties: {
        toolset_name: { type: 'string', description: 'Toolset that owns the tool, e.g. ActorTools.' },
        tool_name: { type: 'string', description: 'Tool to run, e.g. spawn_actor.' },
        arguments: { type: 'object', description: "Arguments matching the tool's input schema.", additionalProperties: true },
      },
      required: ['toolset_name', 'tool_name'],
    },
    annotations: { readOnlyHint: false, destructiveHint: true, openWorldHint: false },
  },
];

let editorTools = null; // the editor's own tools/list result, once it has answered
let online = null; // unknown until the first message

function log(message) {
  process.stderr.write(`[unreal-mcp bridge] ${message}\n`);
}

function setOnline(value) {
  if (online !== value) {
    online = value;
    log(value ? `connected to ${SERVER_URL}` : `no editor at ${SERVER_URL}; answering for it until it is running`);
  }
}

function send(message) {
  process.stdout.write(JSON.stringify(message) + '\n');
}

function isRequest(message) {
  return message !== null && typeof message === 'object' && typeof message.method === 'string' && message.id !== undefined && message.id !== null;
}

// One POST per message on a fresh connection, so an editor restart never leaves a dead socket behind.
// No response timeout: some tools (Live Coding, big imports) run for minutes.
function post(body) {
  return new Promise((resolve, reject) => {
    const transport = SERVER_URL.protocol === 'https:' ? https : http;
    const headers = {
      'Content-Type': 'application/json',
      Accept: 'application/json, text/event-stream',
      'Content-Length': Buffer.byteLength(body),
    };
    if (TOKEN) {
      headers.Authorization = `Bearer ${TOKEN}`;
    }
    const request = transport.request(SERVER_URL, { method: 'POST', headers, agent: false }, (response) => {
      const chunks = [];
      response.on('data', (chunk) => chunks.push(chunk));
      response.on('end', () =>
        resolve({
          status: response.statusCode || 0,
          type: String(response.headers['content-type'] || ''),
          text: Buffer.concat(chunks).toString('utf8'),
        }),
      );
      response.on('error', reject);
    });
    request.on('error', reject);
    request.end(body);
  });
}

function parseReply(reply) {
  if (!reply.text.trim()) {
    return [];
  }
  if (reply.type.includes('text/event-stream')) {
    const messages = [];
    for (const event of reply.text.split(/\r?\n\r?\n/)) {
      const data = event
        .split(/\r?\n/)
        .filter((line) => line.startsWith('data:'))
        .map((line) => line.slice(5).trimStart())
        .join('\n');
      if (data) {
        messages.push(JSON.parse(data));
      }
    }
    return messages;
  }
  return [JSON.parse(reply.text)];
}

function offlineResult(message) {
  switch (message.method) {
    case 'initialize': {
      const requested = message.params && message.params.protocolVersion;
      return {
        protocolVersion: PROTOCOL_VERSIONS.includes(requested) ? requested : PROTOCOL_VERSIONS[0],
        capabilities: { tools: { listChanged: false } },
        serverInfo: { name: 'unreal-mcp', version: `bridge-${BRIDGE_VERSION}` },
        instructions: INSTRUCTIONS,
      };
    }
    case 'ping':
      return {};
    case 'tools/list':
      return editorTools || { tools: META_TOOLS };
    case 'tools/call':
      return { content: [{ type: 'text', text: OFFLINE_TEXT }], isError: true };
    case 'resources/list':
      return { resources: [] };
    case 'resources/templates/list':
      return { resourceTemplates: [] };
    case 'prompts/list':
      return { prompts: [] };
    default:
      return undefined;
  }
}

function errorReply(message, text) {
  return { jsonrpc: '2.0', id: message.id, error: { code: -32603, message: text } };
}

// Answers what the editor would have, for every request in the message (notifications get no reply).
function replyFor(message, makeReply) {
  if (Array.isArray(message)) {
    const replies = message.filter(isRequest).map(makeReply);
    if (replies.length > 0) {
      send(replies);
    }
  } else if (isRequest(message)) {
    send(makeReply(message));
  }
}

async function handle(line) {
  let message;
  try {
    message = JSON.parse(line);
  } catch {
    send({ jsonrpc: '2.0', id: null, error: { code: -32700, message: 'Parse error' } });
    return;
  }

  let reply;
  try {
    reply = await post(line);
  } catch {
    setOnline(false);
    replyFor(message, (request) => {
      const result = offlineResult(request);
      return result !== undefined ? { jsonrpc: '2.0', id: request.id, result } : errorReply(request, OFFLINE_TEXT);
    });
    return;
  }
  setOnline(true);

  let replies = null;
  try {
    replies = parseReply(reply);
  } catch {
    replies = null;
  }
  if (reply.status >= 200 && reply.status < 300 && replies !== null) {
    for (const response of replies) {
      if (!Array.isArray(message) && message.method === 'tools/list' && response && response.result && Array.isArray(response.result.tools)) {
        editorTools = response.result;
      }
      send(response);
    }
    return;
  }
  // The editor refused the request. Pass on a JSON-RPC error it sent, otherwise explain the HTTP status.
  if (replies && replies.length > 0 && replies.every((response) => response && (response.error || response.result))) {
    replies.forEach(send);
    return;
  }
  const hint = reply.status === 401 ? ' Set UNREAL_MCP_TOKEN to the Auth Token from the plugin settings.' : '';
  const detail = reply.text.trim().slice(0, 300);
  replyFor(message, (request) => errorReply(request, `The editor answered HTTP ${reply.status}.${hint}${detail ? ' ' + detail : ''}`));
}

process.stdout.on('error', () => process.exit(0)); // the client went away
const input = readline.createInterface({ input: process.stdin, crlfDelay: Infinity });
input.on('line', (line) => {
  if (line.trim()) {
    handle(line).catch((error) => log(`error: ${error && error.message ? error.message : error}`));
  }
});
input.on('close', () => process.exit(0));
log(`bridge ${BRIDGE_VERSION} for ${SERVER_URL}`);

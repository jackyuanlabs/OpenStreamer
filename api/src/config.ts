import { readFileSync } from 'node:fs';
import path from 'node:path';
import { z } from 'zod';

const TlsFilesSchema = z.object({
  cert: z.string().default(''),
  key: z.string().default(''),
});

export const ConfigSchema = z.object({
  http: z
    .object({
      host: z.string().default('127.0.0.1'),
      port: z.number().int().min(0).max(65535).default(8080),
      // Serve HTTPS directly. Leave empty when a reverse proxy terminates TLS.
      tls: TlsFilesSchema.default({ cert: '', key: '' }),
      // Set when running behind a reverse proxy (X-Forwarded-* headers).
      trustProxy: z.boolean().default(false),
    })
    .default({ host: '127.0.0.1', port: 8080, tls: { cert: '', key: '' }, trustProxy: false }),
  // Browser origins allowed to open the WebSocket and send API requests.
  allowedOrigins: z.array(z.string()).default([]),
  dataDir: z.string().default('data'),
  // Base64 32-byte key for encrypting SRT passphrases at rest. Generated into
  // <dataDir>/secret.key when empty.
  secretKey: z.string().default(''),
  session: z
    .object({
      ttlHours: z.number().positive().default(168),
      idleHours: z.number().positive().default(24),
      // "auto": Secure cookies when served over HTTPS or behind a trusted proxy.
      secureCookie: z.union([z.boolean(), z.literal('auto')]).default('auto'),
    })
    .default({ ttlHours: 168, idleHours: 24, secureCookie: 'auto' }),
  nodeGateway: z
    .object({
      listen: z.string().default('127.0.0.1:50061'),
      tls: z
        .object({
          enabled: z.boolean().default(false),
          cert: z.string().default(''),
          key: z.string().default(''),
          clientCa: z.string().default(''), // CA for node client certificates (mutual TLS)
        })
        .default({ enabled: false, cert: '', key: '', clientCa: '' }),
      // node id -> token; a manager must present its node's token.
      nodes: z.record(z.string(), z.string().min(16)).default({}),
      heartbeatTtlMs: z.number().int().positive().default(10_000),
    })
    .default({
      listen: '127.0.0.1:50061',
      tls: { enabled: false, cert: '', key: '', clientCa: '' },
      nodes: {},
      heartbeatTtlMs: 10_000,
    }),
  defaults: z
    .object({ userMaxStreams: z.number().int().min(0).default(5) })
    .default({ userMaxStreams: 5 }),
  // Built web UI to serve (web/dist). Empty: API only.
  webDist: z.string().default('../web/dist'),
});

export type Config = z.infer<typeof ConfigSchema> & { baseDir: string };

export function loadConfig(file: string): Config {
  let raw: unknown;
  try {
    // Strip a UTF-8 BOM: Windows editors and PowerShell 5 often write one.
    raw = JSON.parse(readFileSync(file, 'utf8').replace(/^﻿/, ''));
  } catch (e) {
    throw new Error(`cannot read config ${file}: ${(e as Error).message}`);
  }
  const parsed = ConfigSchema.safeParse(raw);
  if (!parsed.success) {
    throw new Error(`invalid config ${file}:\n${z.prettifyError(parsed.error)}`);
  }
  const config = { ...parsed.data, baseDir: path.dirname(path.resolve(file)) };
  validate(config);
  return config;
}

export function configFromObject(raw: unknown, baseDir: string): Config {
  const config = { ...ConfigSchema.parse(raw), baseDir };
  validate(config);
  return config;
}

function validate(config: Config): void {
  const gw = config.nodeGateway;
  const host = gw.listen.slice(0, gw.listen.lastIndexOf(':'));
  const loopback = ['127.0.0.1', 'localhost', '[::1]'].includes(host);
  if (!loopback && !gw.tls.enabled) {
    throw new Error('nodeGateway.tls must be enabled when the node gateway listens beyond loopback');
  }
  for (const [id, token] of Object.entries(gw.nodes)) {
    if (/change-me/i.test(token) && !loopback) throw new Error(`node "${id}" still uses the example token`);
  }
}

/** Resolves a path from the config relative to the config file's folder. */
export function resolvePath(config: Config, p: string): string {
  return path.resolve(config.baseDir, p);
}

import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { buildApp } from './app.ts';
import { loadConfig } from './config.ts';

const here = path.dirname(fileURLToPath(import.meta.url));
const configFile = process.env.OPENSTREAMER_API_CONFIG ?? path.resolve(here, '../config/api.json');

let config;
try {
  config = loadConfig(configFile);
} catch (e) {
  console.error((e as Error).message);
  console.error('Copy api/config/api.example.json to api/config/api.json and adjust it.');
  process.exit(1);
}

const service = await buildApp(config);
const { httpPort, gatewayPort } = await service.listen();
service.app.log.info({ httpPort, gatewayPort }, 'OpenStreamer API Service started');

if ((await service.users.count()) === 0) {
  service.app.log.warn('no users yet: create an administrator with `npm run create-user -- --username admin --role admin`');
}

let closing = false;
for (const signal of ['SIGINT', 'SIGTERM'] as const) {
  process.on(signal, async () => {
    if (closing) return;
    closing = true;
    service.app.log.info({ signal }, 'shutting down');
    await service.close();
    process.exit(0);
  });
}

// Creates a user directly in the database (bootstrap the first administrator).
//   npm run create-user -- --username admin --role admin [--password <pw>] [--max-streams 10]
// Without --password a random one is generated and printed once.
import path from 'node:path';
import { parseArgs } from 'node:util';
import { fileURLToPath } from 'node:url';
import { CreateUserSchema } from '@openstreamer/shared';
import { loadConfig, resolvePath } from '../config.ts';
import { openDatabase } from '../db/index.ts';
import { randomToken } from '../security/crypto.ts';
import { UserRepository } from '../users/repository.ts';

const here = path.dirname(fileURLToPath(import.meta.url));
const { values } = parseArgs({
  options: {
    username: { type: 'string' },
    password: { type: 'string' },
    role: { type: 'string', default: 'user' },
    'max-streams': { type: 'string' },
    config: { type: 'string' },
  },
});

const config = loadConfig(values.config ?? process.env.OPENSTREAMER_API_CONFIG ?? path.resolve(here, '../../config/api.json'));
const generated = values.password ? null : randomToken(12);
const input = CreateUserSchema.parse({
  username: values.username,
  password: values.password ?? generated,
  role: values.role,
  maxStreams: values['max-streams'] ? Number(values['max-streams']) : undefined,
});

const db = await openDatabase(path.join(resolvePath(config, config.dataDir), 'openstreamer.db'));
try {
  const user = await new UserRepository(db.kysely).create({
    username: input.username,
    password: input.password,
    role: input.role,
    maxStreams: input.maxStreams ?? config.defaults.userMaxStreams,
  });
  console.log(`Created ${user.role} "${user.username}" (media folder: <mediaRoot>/${user.media_dir}/)`);
  if (generated) console.log(`Generated password: ${generated}`);
} catch (e) {
  console.error((e as Error).message);
  process.exitCode = 1;
} finally {
  await db.close();
}

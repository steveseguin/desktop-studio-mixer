// Compatibility for clients configured before the native stdio server shipped.
// Resolve the matching app first so PATH and the working directory are irrelevant.
import { spawnSync } from 'node:child_process';
import { existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { executablePath } from './studio-client.mjs';

const local = ['../../desktop-studio.exe', '../../build-mixer/bin/desktop-studio.exe']
  .map(relative => fileURLToPath(new URL(relative, import.meta.url)))
  .find(existsSync);
const program = local || await executablePath();
const result = spawnSync(program, ['--studio-mcp', ...process.argv.slice(2)], {
  stdio: 'inherit', windowsHide: true, shell: false
});
if (result.error) console.error('Could not start Desktop Studio MCP:', result.error.message);
process.exitCode = result.status ?? 1;

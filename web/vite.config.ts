import react from '@vitejs/plugin-react';
import { defineConfig } from 'vite';

// Dev: the UI runs on Vite (5173) and proxies /api (REST + WebSocket) to the API Service.
// Production: `npm run build` and the API Service serves web/dist itself.
export default defineConfig({
  plugins: [react()],
  server: {
    port: 5173,
    proxy: {
      '/api': { target: 'http://127.0.0.1:8080', ws: true },
    },
  },
  build: { sourcemap: true },
});

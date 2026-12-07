import { defineConfig } from 'vite';
import basicSsl from '@vitejs/plugin-basic-ssl';

export default defineConfig(({ mode }) => ({
  base: './',
  plugins: mode === 'phone' ? [basicSsl()] : [],
  assetsInclude: ['**/*.glb', '**/*.wav'],
  build: { assetsInlineLimit: file => (file.endsWith('.glb') || file.endsWith('.wav')) ? false : undefined },
  server: { fs: { allow: ['.', '../shared', '../assets/models', '../assets/audio', '../assets/CREDITS.md'] } },
}));

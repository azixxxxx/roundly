export interface RoundlyLinksConfig {
  githubRelease: string | null;
  download: string | null;
  supportBoosty: string | null;
  supportTribute: string | null;
  supportLava: string | null;
}

// Release destinations are public. Support channels stay unavailable until agreed.
export const ROUNDLY_LINKS: RoundlyLinksConfig = {
  githubRelease: 'https://github.com/azixxxxx/roundly/releases/tag/v1.2.0.0',
  download: 'https://github.com/azixxxxx/roundly/releases/download/v1.2.0.0/Roundly_1.2.0.0_x64_portable.zip',
  supportBoosty: null,
  supportTribute: null,
  supportLava: null,
};

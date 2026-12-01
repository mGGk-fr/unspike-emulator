// The card images UnSpike knows (compat/roms.ini) and the Visual Pinball tables
// it can rewire (compat/vpx, src/vpx/maps.h). Metadata only: no Stern data.
//
// status: 'runs' (plays, with its table when there is one) or 'known' (the
// image is recognised, the game is not supported yet).

export const games = [
  {
    name: 'Godzilla',
    edition: 'Limited Edition',
    status: 'runs',
    image: {
      file: 'godzilla_le-1_16_0_spike2.Release.8G.sdcard.raw',
      version: '1.16.0',
      md5: 'e5a13f9507237eeb774a59ab64199931',
    },
    table: {
      title: 'Godzilla Limited Edition',
      version: 'v2.6',
      authors: 'marty02',
      site: 'VPUniverse',
      url: 'https://vpuniverse.com/files/file/8449-godzilla-limited-edition/',
      kind: 'ROM table, rewired to the SPIKE 2 machine',
    },
  },
  {
    name: 'Batman 66',
    edition: '',
    status: 'runs',
    image: {
      file: 'batman-1_14_0.Release.8G.sdcard.raw',
      version: '1.14.0',
      md5: '4b448cd37e796c187db6285dcfd062c8',
    },
    table: {
      title: 'Batman 66',
      version: '1.1.0',
      authors: 'Daphishbowl and Mr H.',
      site: 'VPUniverse',
      url: 'https://vpuniverse.com/files/file/6868-batman-66-stern-tribute/',
      kind: 'Scripted tribute, kept as a shadow game',
    },
  },
  {
    name: 'JAWS',
    edition: 'Limited Edition',
    status: 'runs',
    image: {
      file: 'jaws_le-1_02_0.Release.16G.sdcard.raw',
      version: '1.02.0',
      md5: 'a1b1af33768975dc7a53d6e23e8af39b',
      size: '15,494,807,552',
    },
    table: {
      title: 'JAWS 50th Anniversary',
      version: '3.2',
      authors: 'JPSalas & marty',
      site: 'VPUniverse',
      url: 'https://vpuniverse.com/files/file/25943-jaws_50th_anniversary/',
      kind: 'Scripted tribute, kept as a shadow game',
    },
  },
  {
    name: 'Venom',
    edition: 'Pro',
    status: 'known',
    image: {
      file: 'venom_pro-1_07_0.Release.8G.sdcard.raw',
      version: '1.07.0',
      md5: 'd8fc6a20b1a176ab4a3f435db6b65678',
    },
    table: null,
  },
];

// The 8 GB cards above are all of this exact size (an image with its own `size` differs).
export const IMAGE_SIZE = '7,861,174,272';

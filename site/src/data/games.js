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
    name: 'Foo Fighters',
    edition: 'Limited Edition',
    status: 'runs',
    image: {
      file: 'foo_fighters_le-1_05_0_spike2.Release.16G.sdcard.raw',
      version: '1.05.0',
      md5: 'c54e35b04917c533970cb354ed36f80d',
      size: '15,494,807,552',
    },
    table: {
      title: "JP's Foo Fighters",
      version: '0.5.0',
      authors: 'jpsalas',
      site: 'VPForums',
      url: 'https://www.vpforums.org/index.php?app=downloads&showfile=19519',
      kind: 'Scripted tribute, kept as a shadow game',
    },
  },
  {
    name: 'The Mandalorian',
    edition: 'Limited Edition',
    status: 'runs',
    image: {
      file: 'mando_le-1_45_0.Release.8G.sdcard.raw',
      version: '1.45.0',
      md5: 'c84b5b6c191c7531c4a612a031e4aac9',
    },
    table: {
      title: 'The Mandalorian',
      version: 'script v4.0',
      authors: 'marty & jpsalas',
      site: 'VPUniverse',
      url: 'https://vpuniverse.com/files/file/16087-the-mandalorian/',
      kind: 'Scripted tribute, kept as a shadow game',
    },
  },
  {
    name: 'Aerosmith',
    edition: 'Pro',
    status: 'runs',
    image: {
      file: 'aerosmith-1_16_0.Release.8G.sdcard.raw',
      version: '1.16.0',
      md5: '3ddd330d45894b848f2c606a715e7e80',
    },
    table: {
      title: 'Aerosmith (Original 2021)',
      version: '1.01',
      authors: 'Allknowing2012',
      site: 'Google Drive',
      url: '',
      kind: 'Scripted tribute, kept as a shadow game',
    },
  },
  {
    name: 'Deadpool',
    edition: 'Pro',
    status: 'runs',
    image: {
      file: 'deadpool_pro-1_16_0.Release.8G.sdcard.raw',
      version: '1.16.0',
      md5: 'da6bad2e4d08330250667eb1cf94fae8',
    },
    table: {
      title: 'JP\'s Deadpool',
      version: '6.1.0',
      authors: 'jpsalas',
      site: 'VPForums',
      url: 'https://www.vpforums.org/index.php?app=downloads&showfile=15967',
      kind: 'Scripted tribute, kept as a shadow game',
      alt: {
        title: 'Deadpool v610 nfozzy Color Rush',
        version: '1.0.0',
        authors: 'masonm',
        site: 'VPUniverse',
        url: 'https://vpuniverse.com/files/file/28212-deadpool-v610-nfozzy-color-rush/',
      },
    },
  },
  {
    name: 'Guardians of the Galaxy',
    edition: 'Pro',
    status: 'runs',
    image: {
      file: 'guardians-1_15_0.Release.8G.sdcard.raw',
      version: '1.15.0',
      md5: 'f0e93edbd011bd500e646cdbfea5e29b',
    },
    table: {
      title: 'Guardians of the Galaxy',
      version: '2.1.1',
      authors: 'Pincredibles',
      site: 'VPUniverse',
      url: 'https://vpuniverse.com/files/file/6127-guardians-of-the-galaxy/',
      kind: 'Scripted tribute, kept as a shadow game',
    },
  },
  {
    name: 'Guardians of the Galaxy',
    edition: 'Limited Edition',
    status: 'runs',
    image: {
      file: 'guardians_le-1_15_0.Release.8G.sdcard.raw',
      version: '1.15.0',
      md5: 'e2c5a1439dfe370c660869ccd54931b6',
    },
    table: {
      title: 'Guardians of the Galaxy',
      version: '2.1.1',
      authors: 'Pincredibles',
      site: 'VPUniverse',
      url: 'https://vpuniverse.com/files/file/6127-guardians-of-the-galaxy/',
      kind: 'Scripted tribute, kept as a shadow game',
    },
  },
  {
    name: 'Iron Maiden: Legacy of the Beast',
    edition: 'Limited Edition',
    status: 'runs',
    image: {
      file: 'iron_maiden_le-1_18_0.Release.8G.sdcard.raw',
      version: '1.18.0',
      md5: '257fa083df8f7888fa0a11e1c12c43aa',
    },
    table: {
      title: 'Iron Maiden Legacy of the Beast (Original 2022) VPW',
      version: '1.0.12',
      authors: 'Team Hackjob + VPW',
      site: 'VPUniverse',
      url: 'https://vpuniverse.com/files/file/12603-iron-maiden-legacy-of-the-beast-original-2022-vpw/',
      kind: 'Scripted tribute, kept as a shadow game',
    },
  },
  {
    name: 'James Bond 007',
    edition: 'Pro',
    status: 'runs',
    image: {
      file: 'james_bond_pro-1_06_0.Release.16G.sdcard.raw',
      version: '1.06.0',
      md5: '29479077e980afd8d9835f815ff60fd8',
      size: '15,494,807,552',
    },
    table: {
      title: 'BOND for Visual Pinball X',
      version: '4.3',
      authors: 'marty & jpsalas',
      site: 'VPUniverse',
      url: 'https://vpuniverse.com/files/file/11827-bond-60-th/',
      kind: 'Scripted tribute, kept as a shadow game',
    },
  },
  {
    name: 'Rush',
    edition: 'Limited Edition',
    status: 'known',
    image: {
      file: 'rush_le-1_19_0.Release.16G.sdcard.raw',
      version: '1.19.0',
      md5: '82bdd6df8cc2fc2fd2eb6da0e4c3ac45',
      size: '15,494,807,552',
    },
    table: null,
  },
  {
    name: 'Star Wars',
    edition: 'Pro',
    status: 'known',
    image: {
      file: 'star_wars_pro-1_31_0.Release.8G.sdcard.raw',
      version: '1.31.0',
      md5: '1a69b9a395307a44e35af4c9ec7a279c',
    },
    table: null,
  },
  {
    name: 'Stranger Things',
    edition: 'Limited Edition',
    status: 'known',
    image: {
      file: 'stranger_things_le-1_13_0.Release.8G.sdcard.raw',
      version: '1.13.0',
      md5: '3329984fbdb04e58fa120024f7ca1873',
    },
    table: null,
  },
  {
    name: 'Black Knight: Sword of Rage',
    edition: 'Limited Edition',
    status: 'runs',
    image: {
      file: 'sword_of_rage_le-1_19_0.Release.8G.sdcard.raw',
      version: '1.19.0',
      md5: '4ef63fee7791d9fb9dc5fb5a9917f98e',
    },
    table: {
      title: 'Black Knight Sword Of Rage LE (Stern 2019)',
      version: '',
      authors: 'Vinch52, reworked by Meakin68',
      site: 'VPUniverse',
      url: 'https://vpuniverse.com/files/file/32118-black-knight-sword-of-rage-stern-2019/',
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

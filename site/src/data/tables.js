// The Visual Pinball tables UnSpike's patcher can prepare: the maps built in from
// spike2-vpx (compat/vpx, src/vpx/maps_list.h), by Stern game. A table plays once
// its game's card image is known too (games.js, compat/roms.ini).
//
// kind: 'rom' (a table built for another ROM, rewired to the SPIKE 2 machine) or
// 'tribute' (a scripted table, kept as a shadow game while the machine plays).

export const SPIKE2VPX_MAPS = 'main (after 0.6.1)';

export const tables = [
  { game: 'Aerosmith', editions: 'Pro', kind: 'tribute',
    releases: [{ title: 'Aerosmith (Original 2021) 1.01', url: 'https://vpuniverse.com/files/file/13403-aerosmith-pro-sterntribute-2017-v102zip-with-vr/?changelog=3668' }] },
  { game: 'Batman ’66', editions: 'Batman ’66', kind: 'tribute',
    releases: [{ title: 'Batman 66 1.1.0', url: 'https://vpuniverse.com/files/file/6868-batman-66-stern-tribute/' }] },
  { game: 'The Beatles', editions: 'The Beatles', kind: 'rom',
    releases: [{ title: 'The Beatles v007', url: 'https://vpuniverse.com/files/file/27903-the-beatles/' }] },
  { game: 'Black Knight: Sword of Rage', editions: 'LE', kind: 'tribute',
    releases: [{ title: 'Black Knight Sword Of Rage LE', url: 'https://vpuniverse.com/files/file/32118-black-knight-sword-of-rage-stern-2019/' }] },
  { game: 'Deadpool', editions: 'Pro', kind: 'tribute',
    releases: [
      { title: 'JP’s Deadpool 7.0.0 or 6.1.0', url: 'https://www.vpforums.org/index.php?app=downloads&showfile=15967' },
      { title: 'Deadpool v610 nfozzy Color Rush 1.0.0', url: 'https://vpuniverse.com/files/file/28212-deadpool-v610-nfozzy-color-rush/' },
    ] },
  { game: 'Foo Fighters', editions: 'Pro, LE', kind: 'tribute',
    releases: [{ title: 'JP’s Foo Fighters 0.5.0', url: 'https://www.vpforums.org/index.php?app=downloads&showfile=19519' }] },
  { game: 'Godzilla', editions: 'LE', kind: 'rom',
    releases: [
      { title: 'Godzilla Limited Edition v2.6', url: 'https://vpuniverse.com/files/file/8449-godzilla-limited-edition/' },
      { title: 'Godzilla 70th Anniversary Premium v3.1', url: 'https://vpuniverse.com/files/file/26391-godzilla-70th-anniversary-premium/' },
    ] },
  { game: 'Guardians of the Galaxy', editions: 'Pro, LE', kind: 'tribute',
    releases: [{ title: 'Guardians of the Galaxy 2.1.1', url: 'https://vpuniverse.com/files/file/6127-guardians-of-the-galaxy/' }] },
  { game: 'Iron Maiden: Legacy of the Beast', editions: 'LE', kind: 'tribute',
    releases: [{ title: 'Iron Maiden (Original 2022) VPW 1.0.12', url: 'https://vpuniverse.com/files/file/12603-iron-maiden-legacy-of-the-beast-original-2022-vpw/' }] },
  { game: 'James Bond 007', editions: 'Pro, LE', kind: 'tribute',
    releases: [{ title: 'BOND for Visual Pinball X 4.3', url: 'https://vpuniverse.com/files/file/11827-bond-60-th/' }] },
  { game: 'JAWS', editions: 'LE', kind: 'tribute',
    releases: [{ title: 'JAWS 50th Anniversary 3.2', url: 'https://vpuniverse.com/files/file/25943-jaws_50th_anniversary/' }] },
  { game: 'John Wick', editions: 'Pro, LE', kind: 'tribute',
    releases: [{ title: 'John Wick 3.0', url: 'https://vpuniverse.com/files/file/32204-john-wick-legend/' }] },
  { game: 'Jurassic Park', editions: 'Pro, LE', kind: 'tribute',
    releases: [
      { title: 'Jurassic Park Pro Le 4.02', url: 'https://vpuniverse.com/files/file/20502-jurassic-park-pro-le/' },
      { title: 'Jurassic Park 30TH LE Tribute 2.0', url: 'https://vpuniverse.com/files/file/20485-jurassic-park-30th-le-stern-2023-tribute/' },
    ] },
  { game: 'The Mandalorian', editions: 'LE', kind: 'tribute',
    releases: [{ title: 'The Mandalorian (script v4.0)', url: 'https://vpuniverse.com/files/file/16087-the-mandalorian/' }] },
  { game: 'Metallica Remastered', editions: 'SPIKE 2', kind: 'rom',
    releases: [{ title: 'Metallica Premium Monsters VPW 2.0.2', url: 'https://vpuniverse.com/files/file/6058-metallica-premium-monsters-stern-2013-vpw-mod/' }] },
  { game: 'The Munsters', editions: 'Pro', kind: 'tribute',
    releases: [
      { title: 'Munsters (Original 2020) 1.05', url: 'https://vpuniverse.com/files/file/10068-munsters-original-2020-105vpx/' },
      { title: 'The Munsters Pro MOD 1.0.0', url: 'https://vpuniverse.com/files/file/33195-the-munsters-prooriginal-2020-mod/' },
    ] },
  { game: 'Rush', editions: 'LE', kind: 'tribute',
    releases: [{ title: 'Rush LE Tribute 2.0.2', url: 'https://vpuniverse.com/files/file/32514-rush-le-tribute-20/' }] },
  { game: 'Star Wars (2017)', editions: 'Pro', kind: 'tribute',
    releases: [{ title: 'Llyrric’s Stern-layout build (July 13, 2025)', url: 'https://vpuniverse.com/forums/topic/6988-star-wars-2017-stern-inspired/page/2/' }] },
  { game: 'Teenage Mutant Ninja Turtles', editions: 'Pro, LE', kind: 'rom',
    releases: [{ title: 'TMNT (Stern–Data East mash-up) v2.86d', url: 'https://vpuniverse.com/files/file/22296-teenage-mutant-ninja-turtles-stern-data-east-remix-v286-table/' }] },
];

export const MAP_COUNT = 31;

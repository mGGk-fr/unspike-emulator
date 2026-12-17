// catalog.h - the cards UnSpike knows (compat/roms.ini, built in) and the Add game
// wizard's links (compat/wizard.ini).
#pragma once
#include <QString>
#include <QVector>

struct Card {
    QString id, title, file, md5, game, env, switches, nodes;
    quint64 size = 0;
    int root = 2, boot = 1, games = 3;
};

struct TableOpt {
    QString stem, name, by, describe, url, output, fromDescribe, fromUrl;
    int rev = 1;
    bool buildsOn = false;
};

struct WizCard {
    int card = -1;
    QString romUrl, tableUrl, romZip;
    QVector<TableOpt> tables;
};

struct Catalog {
    QVector<Card> cards;
    QString commonEnv;
    QVector<WizCard> wizard;
};

Catalog loadCatalog();
QString sortKey(const QString& title);

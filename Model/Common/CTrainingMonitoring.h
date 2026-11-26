#ifndef CTRAININGMONITORING_H
#define CTRAININGMONITORING_H

#include <QObject>
#include <QCoreApplication>
#include <QThread>
#include <QtNetwork/QNetworkAccessManager>
#include "UtilsGlobal.hpp"


class CTrainingMonitoring: public QObject
{
    Q_OBJECT

    using MapString = std::map<std::string, std::string>;

    public:

        CTrainingMonitoring(QNetworkAccessManager* pNetworkMgr);

        void    setMLflowConfig(const std::string& key, const std::string& value);
        void    setTensorboadConfig(const std::string& key, const std::string& value);

        void    checkMLflowServer();
        void    checkTensorboardServer();

    private:

        bool    migrateMLflowFileStore();
        bool    hasMLflowFileStoreData(const QString& storeFolder) const;
        bool    normalizeMLflowFileUris(const QString& dbPath) const;
        void    removeMLflowDatabase(const QString& dbPath) const;

    private:

        MapString               m_mlflowConfig;
        MapString               m_tensorboardConfig;
        QNetworkAccessManager*  m_pNetworkMgr = nullptr;
};

#endif // CTRAININGMONITORING_H

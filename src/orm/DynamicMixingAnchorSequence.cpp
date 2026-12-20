#include "DynamicMixingAnchorSequence.h"
#include "DynamicMixingAnchorSequence_p.h"

#include <cstddef>
#include <cstdint>
#include <utility>

#include <dini/engine.h>
#include <opendspx/dynamicmixinganchor.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/DynamicMixingAnchor.h>
#include <dspxmodelORM/Sources.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>

namespace dspx {

    namespace {

        dini::QuerySpec orderedDynamicMixingAnchorQuery(Handle sourcesHandle,
                                                        dini::SortDirection direction = dini::SortDirection::Ascending) {
            return dini::QuerySpec {
                .filter = orm::parentFilter(Schema::dynamicMixingAnchorParent(), sourcesHandle),
                .sortKeys = orm::sortKeys(orm::dynamicMixingAnchorOrderSpec(), direction),
            };
        }

        QList<DynamicMixingAnchor *> dynamicMixingAnchorsFromView(ModelPrivate *model, const dini::View &view) {
            QList<DynamicMixingAnchor *> result;
            for (const auto &snapshot : view.toVector()) {
                if (auto *item = model->ensure<DynamicMixingAnchor>(snapshot)) {
                    result.append(item);
                }
            }
            return result;
        }

        DynamicMixingAnchor *queryDynamicMixingAnchor(ModelPrivate *model,
                                                      Handle sourcesHandle,
                                                      dini::ComparisonOperator comparison,
                                                      std::int64_t position,
                                                      dini::SortDirection direction) {
            auto filter = dini::FilterExpression::all({
                orm::parentFilter(Schema::dynamicMixingAnchorParent(), sourcesHandle),
                dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::dynamicMixingAnchorPositionColumn()),
                                                    comparison,
                                                    dini::Value(position))),
            });
            const auto view = model->engine->query(Schema::dynamicMixingAnchorTable(), {
                .filter = std::move(filter),
                .sortKeys = orm::sortKeys(orm::dynamicMixingAnchorOrderSpec(), direction),
            });
            if (auto snapshot = orm::firstSnapshot(view)) {
                return model->ensure<DynamicMixingAnchor>(*snapshot);
            }
            return nullptr;
        }

    }

    DynamicMixingAnchorSequencePrivate::DynamicMixingAnchorSequencePrivate(DynamicMixingAnchorSequence *q,
                                                                           Sources *sources)
        : q_ptr(q), sources(sources), jsIterable(new JSIterable(q, JSIterable::Sequence)) {
    }

    void DynamicMixingAnchorSequencePrivate::refresh(bool notify) {
        Q_Q(DynamicMixingAnchorSequence);
        auto *modelData = ModelPrivate::get(sources->model());
        const auto view = modelData->engine->query(Schema::dynamicMixingAnchorTable(),
                                                   orderedDynamicMixingAnchorQuery(sources->handle()));
        const auto newSize = static_cast<int>(view.count());
        DynamicMixingAnchor *newFirst = nullptr;
        DynamicMixingAnchor *newLast = nullptr;
        if (auto firstSnapshot = orm::firstSnapshot(view)) {
            newFirst = modelData->ensure<DynamicMixingAnchor>(*firstSnapshot);
        }
        if (newSize > 0) {
            const auto lastView = modelData->engine->query(
                Schema::dynamicMixingAnchorTable(),
                orderedDynamicMixingAnchorQuery(sources->handle(), dini::SortDirection::Descending));
            if (auto lastSnapshot = orm::firstSnapshot(lastView)) {
                newLast = modelData->ensure<DynamicMixingAnchor>(*lastSnapshot);
            }
        }

        const bool sizeChanged = size != newSize;
        const bool firstChanged = first != newFirst;
        const bool lastChanged = last != newLast;
        size = newSize;
        first = newFirst;
        last = newLast;

        if (!notify) {
            return;
        }
        if (sizeChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->sizeChanged(sequence->size()); });
        }
        if (firstChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->firstItemChanged(sequence->firstItem()); });
        }
        if (lastChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->lastItemChanged(sequence->lastItem()); });
        }
    }

    DynamicMixingAnchorSequence::DynamicMixingAnchorSequence(Sources *sources)
        : QObject(sources), d_ptr(new DynamicMixingAnchorSequencePrivate(this, sources)) {
    }

    DynamicMixingAnchorSequence::~DynamicMixingAnchorSequence() = default;

    int DynamicMixingAnchorSequence::size() const {
        Q_D(const DynamicMixingAnchorSequence);
        return d->size;
    }

    DynamicMixingAnchor *DynamicMixingAnchorSequence::firstItem() const {
        Q_D(const DynamicMixingAnchorSequence);
        return d->first;
    }

    DynamicMixingAnchor *DynamicMixingAnchorSequence::lastItem() const {
        Q_D(const DynamicMixingAnchorSequence);
        return d->last;
    }

    QList<DynamicMixingAnchor *> DynamicMixingAnchorSequence::slice(int position, int length) const {
        if (position < 0 || length <= 0) {
            return {};
        }
        const auto queryEnd = static_cast<std::int64_t>(position) + static_cast<std::int64_t>(length);
        auto *modelData = ModelPrivate::get(sources()->model());
        auto filter = dini::FilterExpression::all({
            orm::parentFilter(Schema::dynamicMixingAnchorParent(), sources()->handle()),
            dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::dynamicMixingAnchorPositionColumn()),
                                                dini::ComparisonOperator::GreaterOrEqual,
                                                dini::Value(static_cast<std::int64_t>(position)))),
            dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::dynamicMixingAnchorPositionColumn()),
                                                dini::ComparisonOperator::Less,
                                                dini::Value(queryEnd))),
        });
        const auto view = modelData->engine->query(Schema::dynamicMixingAnchorTable(), {
            .filter = std::move(filter),
            .sortKeys = orm::sortKeys(orm::dynamicMixingAnchorOrderSpec()),
        });
        return dynamicMixingAnchorsFromView(modelData, view);
    }

    QList<DynamicMixingAnchor *> DynamicMixingAnchorSequence::sliceEffective(int position, int length) const {
        if (position < 0 || length <= 0) {
            return {};
        }
        const auto queryStart = static_cast<std::int64_t>(position);
        const auto queryEnd = queryStart + static_cast<std::int64_t>(length);
        auto *modelData = ModelPrivate::get(sources()->model());
        auto result = slice(position, length);

        auto *left = queryDynamicMixingAnchor(modelData,
                                              sources()->handle(),
                                              dini::ComparisonOperator::LessOrEqual,
                                              queryStart,
                                              dini::SortDirection::Descending);
        if (left && (result.isEmpty() || result.first() != left)) {
            result.prepend(left);
        }

        auto *right = queryDynamicMixingAnchor(modelData,
                                               sources()->handle(),
                                               dini::ComparisonOperator::GreaterOrEqual,
                                               queryEnd,
                                               dini::SortDirection::Ascending);
        if (right) {
            result.append(right);
        }
        return result;
    }

    bool DynamicMixingAnchorSequence::contains(DynamicMixingAnchor *item) const {
        return item && item->dynamicMixingAnchorSequence() == this;
    }

    bool DynamicMixingAnchorSequence::insertItem(DynamicMixingAnchor *item) {
        auto *modelData = ModelPrivate::get(sources()->model());
        if (modelData->recordAssociation(item, Schema::dynamicMixingAnchorParent().column(),
                                         dini::Value::null(), orm::valueFromHandle(sources()->handle()))) return true;
        if (ModelPrivate::get(sources()->model())->deferMutation(this, &DynamicMixingAnchorSequence::insertItem, item)) {
            return true;
        }
        if (!item || item->model() != sources()->model() || item->dynamicMixingAnchorSequence()) {
            return false;
        }
        ModelPrivate::get(sources()->model())->update(item->handle(), Schema::dynamicMixingAnchorParent().column(), orm::valueFromHandle(sources()->handle()));
        return true;
    }

    bool DynamicMixingAnchorSequence::removeItem(DynamicMixingAnchor *item) {
        auto *modelData = ModelPrivate::get(sources()->model());
        if (modelData->recordAssociation(item, Schema::dynamicMixingAnchorParent().column(),
                                         orm::valueFromHandle(sources()->handle()), dini::Value::null())) return true;
        if (ModelPrivate::get(sources()->model())->deferMutation(this, &DynamicMixingAnchorSequence::removeItem, item)) {
            return true;
        }
        if (!contains(item)) {
            return false;
        }
        ModelPrivate::get(sources()->model())->update(item->handle(), Schema::dynamicMixingAnchorParent().column(), dini::Value::null());
        return true;
    }

    bool DynamicMixingAnchorSequence::moveItem(DynamicMixingAnchor *item, DynamicMixingAnchorSequence *sequence) {
        auto *modelData = ModelPrivate::get(sources()->model());
        if (sequence && sequence != this && sequence->sources()->model() == sources()->model() &&
            modelData->recordAssociation(item, Schema::dynamicMixingAnchorParent().column(),
                                         orm::valueFromHandle(sources()->handle()),
                                         orm::valueFromHandle(sequence->sources()->handle()))) return true;
        if (ModelPrivate::get(sources()->model())->deferMutation(this, &DynamicMixingAnchorSequence::moveItem, item, sequence)) {
            return true;
        }
        if (!contains(item) || !sequence || sequence->sources()->model() != sources()->model() || sequence->contains(item)) {
            return false;
        }
        ModelPrivate::get(sources()->model())->update(item->handle(), Schema::dynamicMixingAnchorParent().column(), orm::valueFromHandle(sequence->sources()->handle()));
        return true;
    }

    Sources *DynamicMixingAnchorSequence::sources() const {
        Q_D(const DynamicMixingAnchorSequence);
        return d->sources;
    }

    std::vector<opendspx::DynamicMixingAnchor> DynamicMixingAnchorSequence::toOpenDSPX() const {
        std::vector<opendspx::DynamicMixingAnchor> result;
        for (auto anchor = firstItem(); anchor; anchor = anchor->nextItem()) {
            result.push_back(anchor->toOpenDSPX());
        }
        return result;
    }

    void DynamicMixingAnchorSequence::fromOpenDSPX(const std::vector<opendspx::DynamicMixingAnchor> &anchors) {
        if (ModelPrivate::get(sources()->model())->deferMutation(this, &DynamicMixingAnchorSequence::fromOpenDSPX, anchors)) {
            return;
        }
        auto *modelData = ModelPrivate::get(sources()->model());
        modelData->clearAssociatedSequence(this);
        QList<DynamicMixingAnchor *> items;
        for (const auto &source : anchors) {
            auto *item = sources()->model()->createDynamicMixingAnchor();
            item->fromOpenDSPX(source);
            items.append(item);
        }
        modelData->insertAssociatedItems(this, items);
    }

}


#include "moc_DynamicMixingAnchorSequence.cpp"
